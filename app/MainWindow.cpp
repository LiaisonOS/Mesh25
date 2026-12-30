//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : Mesh25 main window. Tabbed rooms/DMs driven by the in-process
//           MeshEngine (engineEvent/command), no external bridge. View menu:
//           Dark/Light palette, font size, custom colours (persisted).
//

#include <QSaveFile>
#include "Instance.h"
#include "MainWindow.h"
#include "Theme.h"
#include "ChatOrder.h"
#include "WindowMemory.h"
#include "MailWindow.h"
#include "NetMapWindow.h"
#include "RangeTestWindow.h"
#include "RawViewWindow.h"
#include "WxService.h"
#include "AudioLevels.h"
#include "Geo.h"
#include "MeshEngine.h"
#ifdef MESH25_DRILL
#include "ScenarioRunner.h"
#endif
#include "KissTnc.h"
#include "Keystore.h"
#include "Crypto.h"
#include "RemoteHead.h"
#include "CotBridge.h"
#include "ObjectManagerDialog.h"
#include "TakIdentity.h"
#include <QNetworkInterface>
#include <QHostAddress>
#include <QSpinBox>
#include <QCheckBox>
#include <QScrollArea>

#include <QCoreApplication>
#include <QBrush>
#include <QCloseEvent>
#include <QTcpSocket>
#include <QWidget>
#include <QFile>
#include <QDir>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QFrame>
#include <QTabWidget>
#include <QTabBar>
#include <QTextEdit>
#include <QLineEdit>
#include <QPushButton>
#include <QListWidget>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <QSplitter>
#include <QTimer>
#include <QInputDialog>
#include <QFileDialog>
#include <QColorDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QListWidgetItem>
#include <QMenuBar>
#include <QMenu>
#include <QAction>
#include <QActionGroup>
#include <QKeySequence>
#include <QShortcut>
#include <QApplication>
#include <QComboBox>
#include <QPlainTextEdit>
#include <QAbstractSpinBox>
#include <QKeyEvent>
#include <QRandomGenerator>
#include <QSettings>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QDateTime>
#include <QScrollBar>
#include <QStyle>
#include <QRegularExpression>
#include <algorithm>
#include <QPair>
#include <QFileInfo>
#include <QMessageBox>
#include <QTableWidget>
#include <QTextBrowser>
#include <QScreen>
#include <QGuiApplication>
#include <QHeaderView>
#include <QAbstractItemView>

// Default rooms. Codes go in the AX.25 destination address field, so each MUST
// be 6 characters or fewer: a longer name is silently truncated on the wire and
// the receiver's joined-room check then misses it, so the traffic vanishes with
// no error anywhere. ("WEATHER" is 7 — hence "WX".)
static const struct { const char *code; const char *label; } kDefaultRooms[] = {
    { "CQ",     "CQ"        },
    { "WX",     "Weather"   },
    { "LOUNGE", "Lounge"    },
    { "EMERG",  "Emergency" },
};

MainWindow::MainWindow(const QString &kissDevice, int baud, QWidget *parent)
    : QMainWindow(parent)
{
    m_kissDevice = kissDevice;
    m_baud = baud;
    // Two copies on one PC (two nets): each window says which radio it is.
    setWindowTitle(titleText());
    resize(680, 580);

    loadSettings();   // theme/font/colors before building UI

    QWidget *central = new QWidget(this);
    QVBoxLayout *root = new QVBoxLayout(central);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    m_status = new QLabel("Starting…", central);
    root->addWidget(m_status);

    // NOTE: no drill indicator in this window, by design. The main window is
    // what gets recorded, and it must look IDENTICAL whether a scenario is
    // running or not — a widget appearing would also shift the layout
    // mid-take. Drill state lives in a separate window (Scenario ▸ Drill
    // monitor) and in scenario-<station>.log.

    m_gpsLabel = new QLabel("📍 position: —", central);
    m_gpsLabel->setToolTip("Position used for your beacon. GPS live = from gpsd; "
                           "manual = the grid in your operator profile.");
    root->addWidget(m_gpsLabel);
    // The quick-action buttons that used to sit on this row and on the tab
    // bar corner now live in ONE row at the right end of the menu bar — see
    // setupMenu() (operator request 2026-12-11).

    m_kissBar = new QFrame(central);
    m_kissBar->setStyleSheet("QFrame { background:#5c1a1a; border:1px solid #cc4444; border-radius:4px; }"
                             "QLabel { color:#ffd6d6; border:none; }");
    QHBoxLayout *kissLay = new QHBoxLayout(m_kissBar);
    kissLay->setContentsMargins(8, 4, 8, 4);
    m_kissLbl = new QLabel(m_kissBar);
    m_kissLbl->setWordWrap(true);
    QPushButton *kissBtn = new QPushButton("🔌 Reconnect", m_kissBar);
    kissBtn->setToolTip("Close the KISS link and open it again (no need to restart Mesh25)");
    kissBtn->setStyleSheet("QPushButton { background:" + Mesh25Theme::accent() + "; color:#1a1a1a; font-weight:bold; padding:4px 14px; }");
    QPushButton *kissClose = new QPushButton("✕", m_kissBar);
    kissClose->setToolTip("Hide this (a quiet frequency can be normal)");
    kissClose->setFixedWidth(34);
    kissLay->addWidget(m_kissLbl, 1);
    kissLay->addWidget(kissBtn);
    kissLay->addWidget(kissClose);
    connect(kissClose, &QPushButton::clicked, this, [this]() {
        m_kissWaitRadio = false;
        if (m_kissHide) m_kissHide->stop();
        m_kissBar->hide();
    });
    connect(kissBtn, &QPushButton::clicked, this, [this]() {
        if (!m_tnc) return;
        m_kissLbl->setText(QString("Reconnecting to the KISS TNC (%1)…").arg(m_kissDevice));
        appendSystem(activeChannelKey(), QString("Reconnecting the KISS TNC: %1").arg(m_kissDevice));
        m_kissManual = true;
        m_tnc->reconnect();
        m_kissManual = false;
    });
    m_kissBar->hide();
    root->addWidget(m_kissBar);

    m_tabs = new QTabWidget(central);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);
    connect(m_tabs, &QTabWidget::currentChanged,    this, &MainWindow::onTabChanged);
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, &MainWindow::onTabCloseRequested);

    // Left: Stations-on-Air roster (beacon-driven). Right: chat tabs.
    QWidget *rosterPanel = new QWidget(central);
    QVBoxLayout *rl = new QVBoxLayout(rosterPanel);
    rl->setContentsMargins(0, 0, 0, 0);
    rl->setSpacing(2);
    QLabel *rosterHdr = new QLabel("STATIONS ON AIR", rosterPanel);
    rosterHdr->setStyleSheet("font-weight: bold; color: #888; padding: 2px;");
    m_roster = new QTreeWidget(rosterPanel);
    m_roster->setHeaderHidden(true);
    m_roster->setToolTip("Direct stations; expand (+) to see who they can relay to.\n"
                         "Double-click a direct station to DM; a relay-only station to relay a message.");
    rl->addWidget(rosterHdr);
    rl->addWidget(m_roster, 1);
    connect(m_roster, &QTreeWidget::itemDoubleClicked, this, &MainWindow::onRosterActivated);
    m_roster->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_roster, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint &p) {
        QTreeWidgetItem *it = m_roster->itemAt(p);
        if (!it) return;
        const QString call = it->data(0, Qt::UserRole).toString();
        if (call.isEmpty() || call == m_me) return;
        QMenu m;
        QAction *msg = m.addAction(QString("✉  Message %1…").arg(call), this, [this, call]() { openDmTo(call); });
        QFont bf = msg->font(); bf.setBold(true); msg->setFont(bf);
        m.addAction(QString("🛰  Traceroute to %1").arg(call), this, [this, call]() { openTrace(call); });
        m.addSeparator();
        m.addAction(QString("🔐 Mark %1's key verified").arg(call), this, [this, call]() {
            QJsonObject c; c.insert("type", "key-verify"); c.insert("call", call); engineCommand(c);
        });
        m.addAction(QString("🔁 Re-fetch %1's key").arg(call), this, [this, call]() {
            QJsonObject c; c.insert("type", "key-request"); c.insert("call", call); engineCommand(c);
        });
        m.exec(m_roster->viewport()->mapToGlobal(p));
    });
    connect(m_roster, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem *it) {
        if (it) m_collapsedByUser.remove(it->data(0, Qt::UserRole).toString());
        if (it) m_expanded.insert(it->data(0, Qt::UserRole).toString());
        fitRosterWidth();
    });
    connect(m_roster, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem *it) {
        if (it) m_collapsedByUser.insert(it->data(0, Qt::UserRole).toString());
        if (it) m_expanded.remove(it->data(0, Qt::UserRole).toString());
        fitRosterWidth();
    });

    m_split = new QSplitter(Qt::Horizontal, central);
    m_split->addWidget(rosterPanel);
    m_split->addWidget(m_tabs);
    m_split->setStretchFactor(0, 0);
    m_split->setStretchFactor(1, 1);
    m_split->setSizes(QList<int>{180, 500});
    m_split->setCollapsible(1, false);     // the chat pane must never collapse to 0
    root->addWidget(m_split, 1);

    QHBoxLayout *row = new QHBoxLayout();
    row->setSpacing(6);
    m_input = new QLineEdit(central);
    m_input->installEventFilter(this);      // Up/Down recall
    qApp->installEventFilter(this);         // type-anywhere -> message field
    m_input->setPlaceholderText("Type a message, press Enter to send…");
    m_send = new QPushButton("Send", central);
    row->addWidget(m_input, 1);
    row->addWidget(m_send);
    root->addLayout(row);

    m_wx = new WxService(this);
    m_wx->setSender([this](const QString &line) -> bool {
        if (!m_engine || !m_tnc || !m_tnc->isConnected())
            return false;                 // held in the service, offered again
        if (!m_joinedRooms.contains(QStringLiteral("WX")))
            joinRoom(QStringLiteral("WX"));
        engineCommand(QJsonObject{ {"type", "tx"}, {"to", "WX"}, {"text", line} });
        return true;
    });
    connect(m_wx, &WxService::enabledChanged, this, [this](bool on) {
        if (on && m_ready) { m_wx->setJitterSeed(m_me); joinRoom(QStringLiteral("WX")); }
    });
    connect(m_wx, &WxService::trouble, this, [this](const QString &msg) {
        appendSystem(m_logs.contains(QStringLiteral("WX"))
                         ? QStringLiteral("WX") : activeChannelKey(), msg);
    });

    // The geographic map exists from startup, HIDDEN: trail recording lives in
    // the map window, and recording must not depend on the operator keeping a
    // window open. Walk 2026-12-13: 58 beacons received while the map was
    // closed left ONE trail point — the whole track existed only on the air.
    m_mapWin = createNetWindow("mapview");
    m_mapWin->setFixedMode(true);

    setCentralWidget(central);
    setupMenu();
    WindowMemory::attach(this, "main");   // size, position, maximized — across runs

    connect(m_send,  &QPushButton::clicked,     this, &MainWindow::sendCurrent);
    connect(m_input, &QLineEdit::returnPressed, this, &MainWindow::sendCurrent);
    connect(m_tabs, &QTabWidget::currentChanged, this, [this] { m_recallPos = -1; });

    for (const auto &r : kDefaultRooms) {
        const QString code = QString::fromLatin1(r.code);
        const QString label = QString::fromLatin1(r.label);
        m_roomLabels.insert(code, label);
        m_defaultCodes.insert(code);
        ensureTab(code, label, /*closable=*/false);
    }

    m_send->setEnabled(false);
    m_input->setEnabled(false);

    applyTheme();     // paint everything with the loaded palette/size

    // Persist chat transcripts: a debounced save after new messages, plus a
    // save on close, so rooms come back the way they were on next launch.
    m_historySaveTimer = new QTimer(this);
    m_historySaveTimer->setSingleShot(true);
    m_historySaveTimer->setInterval(4000);
    connect(m_historySaveTimer, &QTimer::timeout, this, &MainWindow::saveHistory);
    loadHistory();    // restore previous conversations into their tabs

    // Age the roster ("Xm ago") + expire stale stations every 30s.
    m_ageTimer = new QTimer(this);
    m_ageTimer->setInterval(30 * 1000);
    connect(m_ageTimer, &QTimer::timeout, this, &MainWindow::ageRoster);
    m_ageTimer->start();

    connectGpsd();   // live position for beacons/distance (falls back to user.json grid)
    updateGpsLabel();   // show initial position source (manual grid until a fix)

    // Remote head server (phase 1, watch-only). Created before the backend so
    // no event can slip past it; it listens only if the operator turned it on.
    m_remote = new RemoteHead(this);
    m_remote->setSnapshotProvider([this]() { return remoteSnapshot(); });
    m_remote->setAllowTx(QSettings().value("remote/allowtx", false).toBool());
    // A remote head asked to transmit: run it through the SAME path as the
    // local Send button — the engine's outbox/pacing/numbering, no fast lane.
    connect(m_remote, &RemoteHead::headCommand, this, [this](const QJsonObject &o) {
        const QString t = o.value("t").toString();
        if (t == "send") {
            const QString to = o.value("to").toString();
            const QString text = o.value("text").toString();
            if (to.isEmpty() || text.isEmpty()) return;
            QJsonObject c{ {"type", "tx"}, {"to", to}, {"text", text} };
            if (o.contains("via")) c.insert("via", o.value("via"));
            engineCommand(c);
            // The line already appears in the room as ours (engine tx event).
        } else if (t == "sendmail") {
            const QString to = o.value("to").toString();
            if (to.isEmpty()) return;
            // Through the same path as the Compose window: filed in Sent,
            // transmitted, retried, ACK-tracked — all mirrored back to the head.
            mailbox()->composeAndSend(to, o.value("subject").toString(),
                                      o.value("body").toString(),
                                      o.value("mesh").toBool(),
                                      o.value("via").toString(),
                                      o.value("parkHost").toString());
        } else if (t == "beacon") {
            // Same as the operator pressing Beacon now (Ctrl+B): one immediate
            // beacon carrying this station's own grid/text, on air for real.
            beaconNow();
        }
    });
    m_remoteRoster = new QTimer(this);
    m_remoteRoster->setSingleShot(true);
    m_remoteRoster->setInterval(400);     // beacons arrive in bursts: one push
    connect(m_remoteRoster, &QTimer::timeout, this, [this]() {
        m_remote->broadcast("roster", QJsonObject{ { "stations", remoteStationsJson() } });
        feedCot();          // the ATAK bridge gets the same debounced picture
    });
    {
        QSettings s;
        if (s.value("remote/enabled", false).toBool()) {
            const quint16 want = quint16(s.value("remote/port", RemoteHead::kDefaultPort).toUInt());
            // Another Mesh25 on this PC may hold the port: take the next free
            // one and SAY so - the remote head must be given the real number.
            if (m_remote->start(want, true) && m_remote->port() != want) {
                const quint16 got = m_remote->port();
                // The port this copy took is KEPT in its own settings: each copy
                // then has its own stable port, whatever order the radios are
                // started in (the phone was reaching the wrong copy).
                s.setValue("remote/port", got);
                QTimer::singleShot(2000, this, [this, want, got]() {
                    appendSystem("CQ", QString("⚠ Remote access: port %1 is already in use on this computer "
                                               "(another Mesh25, or another program). This copy now uses "
                                               "port %2 and keeps it - give that number to the phone.").arg(want).arg(got));
                });
            }
        }
    }

    // ATAK/TAK bridge: this station hosts a local TAK server; ATAK/WinTAK
    // devices on the LAN connect to it (Station ▸ ATAK / TAK devices…).
    m_cot = new CotBridge(this);
    connect(m_cot, &CotBridge::inboundNote, this,
            [this](const QString &s) { appendSystem("CQ", "🗺 " + s); });
    connect(m_cot, &CotBridge::statusChanged, this,
            [this](const QString &s) { appendSystem("CQ", "🗺 " + s); });
    {
        QSettings s;
        TakIdentity::setExportDir(s.value("atak/dir").toString());
        m_cot->setPort(s.value("atak/port", CotBridge::kDefaultPort).toInt());
        if (s.value("atak/enabled", false).toBool())
            m_cot->setEnabled(true);
    }
    // Cluster (PLAN-cluster.md): the engine bridges only while a peer link is
    // up, on either side — the accepting side needs no configuration at all.
    connect(m_remote, &RemoteHead::peersChanged, this, [this]() {
        engineCommand(QJsonObject{ { "type", "cluster" }, { "on", m_remote->peerLinkUp() } });
        refreshClusterLabels();
    });
    connect(m_remote, &RemoteHead::peerMessage, this, [this](const QJsonObject &o) {
        const QString t = o.value("t").toString();
        if (t == "heard")
            engineCommand(QJsonObject{ { "type", "cluster-rx" },
                                       { "src", o.value("src") }, { "dest", o.value("dest") },
                                       { "info", o.value("info") } });   // base64, engine decodes
        else if (t == "roster")
            engineCommand(QJsonObject{ { "type", "cluster-roster" },
                                       { "stations", o.value("stations") } });
    });
    {
        QSettings s;
        if (s.value("cluster/enabled", false).toBool()
            && !s.value("cluster/host").toString().isEmpty())
            m_remote->connectPeer(s.value("cluster/host").toString(),
                                  quint16(s.value("cluster/port", RemoteHead::kDefaultPort).toUInt()),
                                  s.value("cluster/token").toString());
    }

    initBackend();   // keystore + KISS TNC + in-process MeshEngine
}

// ---- View menu / theming --------------------------------------------------

void MainWindow::setupMenu()
{
    // One operator can run several stations at once — a base on air 24/7 and a
    // mobile. The callsign identifies the operator (and holds the one signing
    // key); the SSID identifies THIS station.
    QMenu *station = menuBar()->addMenu("&Station");
    connect(station->addAction("SSID (this station)…"), &QAction::triggered,
            this, &MainWindow::setStationSsid);
    if (!mesh25::netName().isEmpty()) {
        connect(station->addAction("Net name…"), &QAction::triggered, this, [this] {
            const QString net = mesh25::netName();
            QFile in(mesh25::netsFilePath());
            QJsonObject nets;
            if (in.open(QIODevice::ReadOnly)) nets = QJsonDocument::fromJson(in.readAll()).object();
            in.close();
            QJsonObject names = nets.value("_names").toObject();
            bool ok = false;
            const QString typed = QInputDialog::getText(this, "Net name",
                "A net is known by its frequency (" + mesh25::netMhzText(net) + " MHz).\n"
                "You can give it a name of your own - empty = the frequency alone.\n"
                "The name stays with the net, also after a QSY.",
                QLineEdit::Normal, names.value(net).toString(), &ok).simplified().left(40);
            if (!ok || typed == names.value(net).toString()) return;
            if (typed.isEmpty()) names.remove(net); else names.insert(net, typed);
            nets.insert("_names", names);
            QSaveFile out(mesh25::netsFilePath());
            if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(nets).toJson()) < 0 || !out.commit()) {
                QMessageBox::warning(this, "Net name", "Could not be saved:\n" + out.errorString());
                return;
            }
            // Shown at once in the window title.
            const QString radio = qEnvironmentVariable("MESH25_RADIO_LABEL");
            if (!radio.isEmpty())
                qputenv("MESH25_INSTANCE_LABEL", (radio + " — net " + mesh25::netShown(net, typed)).toUtf8());
            setWindowTitle(titleText());
        });
    }
    if (!mesh25::instanceName().isEmpty()) {
        connect(station->addAction("Net frequency (this radio)…"), &QAction::triggered, this, [this] {
            const QString inst = mesh25::instanceName();
            QFile in(mesh25::netsFilePath());
            QJsonObject nets;
            if (in.open(QIODevice::ReadOnly)) nets = QJsonDocument::fromJson(in.readAll()).object();
            in.close();
            const QString cur = nets.value(inst).toString();
            if (qEnvironmentVariable("MESH25_NET_SOURCE") == QLatin1String("radio")) {
                QMessageBox::information(this, "Net frequency",
                    "This radio tells its frequency itself: " + mesh25::netMhzText(cur) + " MHz.\n\n"
                    "The messages, map and settings are those of that net. To work another net, "
                    "tune the radio and start Mesh25 again.");
                return;
            }
            bool ok = false;
            const QString typed = QInputDialog::getText(this, "Net frequency",
                "Mesh25 keeps messages, map and settings per net, and a net is its frequency.\n"
                "Frequency this radio is on (MHz) - empty = ask me again at the next start:",
                QLineEdit::Normal, mesh25::netMhzText(cur), &ok).replace(',', '.').trimmed();
            if (!ok) return;
            QString khz;
            if (!typed.isEmpty()) {
                bool good = false;
                const double mhz = typed.toDouble(&good);
                if (!good || mhz < 1.8 || mhz > 1300.0) {
                    QMessageBox::warning(this, "Net frequency", "Not a frequency in MHz: " + typed + "\nNothing was changed.");
                    return;
                }
                khz = QString::number(qRound(mhz * 1000.0));
            }
            if (khz == cur) return;
            if (khz.isEmpty()) nets.remove(inst); else nets.insert(inst, khz);
            QSaveFile out(mesh25::netsFilePath());
            if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(nets).toJson()) < 0 || !out.commit()) {
                QMessageBox::warning(this, "Net frequency", "Could not be saved:\n" + out.errorString());
                return;
            }
            QMessageBox::information(this, "Net frequency",
                (khz.isEmpty() ? QString("Mesh25 will ask for this radio's net at its next start.")
                               : "This radio is now on net " + mesh25::netMhzText(khz) + " MHz.")
                + "\n\nIt takes effect the next time Mesh25 starts on this radio: "
                  "this window keeps the data it has open now.");
        });
    }
    connect(station->addAction("📱 Remote access (phone / head)…"), &QAction::triggered,
            this, &MainWindow::openRemoteAccess);
    connect(station->addAction("🗺 ATAK / TAK devices…"), &QAction::triggered,
            this, &MainWindow::openAtakDialog);
    connect(station->addAction("⌖ SAR object library…"), &QAction::triggered, this, [this]{
        ObjectManagerDialog d(this);
        d.exec();
    });
    connect(station->addAction("📡 Cluster (two rigs, one station)…"), &QAction::triggered,
            this, &MainWindow::openCluster);

    QMenu *view = menuBar()->addMenu("&View");

    QMenu *theme = view->addMenu("&Theme");
    m_themeGroup = new QActionGroup(this);
    QAction *dark  = theme->addAction("Dark");
    QAction *light = theme->addAction("Light");
    dark->setCheckable(true); light->setCheckable(true);
    m_themeGroup->addAction(dark); m_themeGroup->addAction(light);
    (m_themeName == "Light" ? light : dark)->setChecked(true);
    connect(dark,  &QAction::triggered, this, &MainWindow::setThemeDark);
    connect(light, &QAction::triggered, this, &MainWindow::setThemeLight);

    view->addSeparator();
    QAction *inc = view->addAction("Increase font\tCtrl++");
    inc->setShortcut(QKeySequence::ZoomIn);
    connect(inc, &QAction::triggered, this, &MainWindow::increaseFont);
    QAction *dec = view->addAction("Decrease font\tCtrl+-");
    dec->setShortcut(QKeySequence::ZoomOut);
    connect(dec, &QAction::triggered, this, &MainWindow::decreaseFont);

    view->addSeparator();
    connect(view->addAction("Text colour…"),       &QAction::triggered, this, &MainWindow::chooseTextColor);
    connect(view->addAction("Background colour…"),  &QAction::triggered, this, &MainWindow::chooseBgColor);
    connect(view->addAction("Reset colours"),       &QAction::triggered, this, &MainWindow::resetColors);

    view->addSeparator();
    connect(view->addAction("Set this room's tab colour…"), &QAction::triggered, this, &MainWindow::setRoomColor);
    connect(view->addAction("Clear this room's tab colour"), &QAction::triggered, this, &MainWindow::clearRoomColor);

    view->addSeparator();
    QAction *clearMsgs = view->addAction("Clear this room's messages");
    clearMsgs->setShortcut(QKeySequence("Ctrl+L"));
    connect(clearMsgs, &QAction::triggered, this, &MainWindow::clearCurrentRoom);
    // Clear EVERY room at once, no confirmation (local view only). Key binding
    // only — no menu entry.
    auto *clearAll = new QShortcut(QKeySequence("Shift+Ctrl+C"), this);
    connect(clearAll, &QShortcut::activated, this, &MainWindow::clearAllRooms);

    QMenu *beacon = menuBar()->addMenu("&Beacon");
    QAction *beaconNowAct = beacon->addAction("Beacon now");
    beaconNowAct->setShortcut(QKeySequence("Ctrl+B"));
    connect(beaconNowAct, &QAction::triggered, this, &MainWindow::beaconNow);
    beacon->addSeparator();
    m_beaconToggleAction = beacon->addAction("Enable beacon");
    m_beaconToggleAction->setCheckable(true);
    m_beaconToggleAction->setChecked(m_beaconEnabled);
    connect(m_beaconToggleAction, &QAction::toggled, this, &MainWindow::toggleBeacon);
    connect(beacon->addAction("Beacon settings…"), &QAction::triggered,
            this, &MainWindow::openBeaconDialog);

    QMenu *mail = menuBar()->addMenu("&Mail");
    QAction *openBox = mail->addAction("Open mailbox");
    openBox->setShortcut(QKeySequence("Ctrl+M"));
    connect(openBox, &QAction::triggered, this, &MainWindow::openMailbox);
    connect(mail->addAction("Compose mail…"), &QAction::triggered, this, &MainWindow::composeMail);
    mail->addSeparator();
    m_requestParkAction = mail->addAction("Request my parked mail (grab all now)");
    connect(m_requestParkAction, &QAction::triggered, this, &MainWindow::requestParkedMail);
    connect(mail->addAction("📦 Park — mail I'm holding for others…"), &QAction::triggered,
            this, &MainWindow::openParkBox);
    m_parkHostAction = mail->addAction("Act as a mailbox station (hold mail for others)");
    m_parkHostAction->setCheckable(true);
    m_parkHostAction->setChecked(m_parkHostEnabled);
    connect(m_parkHostAction, &QAction::toggled, this, &MainWindow::toggleParkHost);

    QMenu *net = menuBar()->addMenu("&Network");
    QAction *pf = net->addAction("Find a relay (Pathfinder)…");
    pf->setShortcut(QKeySequence("Ctrl+F"));
    connect(pf, &QAction::triggered, this, &MainWindow::openPathfinder);
    QAction *nm = net->addAction("Network map");
    nm->setShortcut(QKeySequence("Ctrl+N"));
    connect(nm, &QAction::triggered, this, &MainWindow::openNetworkMap);
    connect(net->addAction("Learned routes…"), &QAction::triggered, this, &MainWindow::openRoutes);
    QAction *tr = net->addAction("Traceroute…");
    tr->setShortcut(QKeySequence("Ctrl+T"));
    connect(tr, &QAction::triggered, this, [this]() { openTrace(); });
    connect(net->addAction("Audio levels… (how loud stations arrive)"), &QAction::triggered,
            this, &MainWindow::openAudioLevels);
    connect(net->addAction("WX alerts… (weather into the WX room)"), &QAction::triggered,
            this, [this]() { if (m_wx) m_wx->openDialog(this); });
    connect(net->addAction("Range test…"), &QAction::triggered, this, [this]() {
        RangeTestWindow *w = rangeWindow();
        w->show(); w->raise(); w->activateWindow();
    });
    QAction *raw = net->addAction("Raw packets… (every frame on the air)");
    raw->setShortcut(QKeySequence("Ctrl+R"));
    connect(raw, &QAction::triggered, this, [this]() {
        RawViewWindow *w = rawViewWindow();
        w->show(); w->raise(); w->activateWindow();
    });
    QAction *mesh = net->addAction("Send a message…");
    mesh->setShortcut(QKeySequence("Ctrl+Shift+M"));
    connect(mesh, &QAction::triggered, this, [this]() { sendMesh(false); });
    connect(net->addAction("Send URGENT via mesh… (Emergency)"), &QAction::triggered,
            this, [this]() { sendMesh(true); });
    net->addSeparator();
    // APRS interop (PLAN-aprs.md): hear the APRS HTs on our frequency — their
    // positions on the map (yellow diamonds), their messages in an APRS tab.
    QAction *aprsAct = net->addAction("📻 APRS interop (hear APRS HTs)");
    aprsAct->setCheckable(true);
    m_aprsOn = QSettings().value("aprs/on", false).toBool();
    aprsAct->setChecked(m_aprsOn);
    connect(aprsAct, &QAction::toggled, this, [this](bool on) {
        m_aprsOn = on;
        QSettings().setValue("aprs/on", on);
        engineCommand(QJsonObject{ {"type", "aprs"}, {"on", on} });
        appendSystem(activeChannelKey(), on
            ? "APRS interop ON — APRS stations heard on this frequency will "
              "appear on the map and open an APRS tab."
            : "APRS interop OFF.");
    });
    net->addSeparator();
    connect(net->addAction("🔌 Reconnect KISS TNC"), &QAction::triggered, this, [this]() {
        if (!m_tnc) return;
        appendSystem(activeChannelKey(), QString("Reconnecting the KISS TNC: %1").arg(m_kissDevice));
        m_kissManual = true;
        m_tnc->reconnect();
        m_kissManual = false;
    });

#ifdef MESH25_DRILL
    // Scripted drill: NO menu and no on-screen indicator anywhere. This window
    // is what gets recorded and must look identical whether a drill is running
    // or not. The three bindings below are the only interface; progress goes to
    // ~/.local/share/liaisonos/mesh25/scenario-<station>.log.
    auto *scLoad = new QShortcut(QKeySequence("Shift+Ctrl+L"), this);
    connect(scLoad, &QShortcut::activated, this, &MainWindow::loadScenario);
    auto *scRoll = new QShortcut(QKeySequence("Shift+Ctrl+R"), this);
    connect(scRoll, &QShortcut::activated, this, &MainWindow::rollScenario);
    auto *scStop = new QShortcut(QKeySequence("Shift+Ctrl+S"), this);
    connect(scStop, &QShortcut::activated, this, &MainWindow::stopScenario);
#endif

    QMenu *keys = menuBar()->addMenu("&Keys");
    QAction *keyMgmt = keys->addAction("🔑 Key management…");
    connect(keyMgmt, &QAction::triggered, this, &MainWindow::openKeys);

    QMenu *help = menuBar()->addMenu("&Help");
    QAction *doc = help->addAction("📖 Documentation / Guide…");
    doc->setShortcut(QKeySequence::HelpContents);          // F1
    connect(doc, &QAction::triggered, this, &MainWindow::openHelp);
    help->addSeparator();
    connect(help->addAction("ℹ About Mesh25…"), &QAction::triggered, this, &MainWindow::openAbout);

    // The five quick-action buttons in ONE row after the Help menu (operator
    // request 2026-12-11): the GPS row and the tab bar stay clean.
    QWidget *quick = new QWidget(menuBar());
    QHBoxLayout *ql = new QHBoxLayout(quick);
    ql->setContentsMargins(4, 2, 6, 2);
    ql->setSpacing(4);
    // Compact padding only — colour and font still come from the window
    // theme, so the buttons stay green. The theme's wide padding here would
    // push the menu bar's minimum width past a 7" screen (xfwm4 then
    // silently refuses to maximize).
    quick->setStyleSheet("QPushButton { padding: 2px 8px; }");
    QPushButton *beaconBtn = new QPushButton("📡 Beacon now", quick);
    beaconBtn->setToolTip("Send one beacon immediately (Ctrl+B): your grid, "
                          "your text and the stations you hear.");
    connect(beaconBtn, &QPushButton::clicked, this, &MainWindow::beaconNow);
    // The geographic SAR map lives here now; Network ▸ Network map is the
    // who-hears-whom graph only (field 2026-12-10).
    QPushButton *mapBtn = new QPushButton("🗺 Map", quick);
    mapBtn->setToolTip("Open the map: stations at their true positions, trails, "
                       "SAR objects, grid and scales.");
    connect(mapBtn, &QPushButton::clicked, this, &MainWindow::openMapView);
    QPushButton *joinBtn = new QPushButton("＋ Room", quick);
    joinBtn->setToolTip("Join a chat room (1-6 letters/digits, e.g. NET1)");
    connect(joinBtn, &QPushButton::clicked, this, &MainWindow::promptJoinRoom);
    QPushButton *dmBtn = new QPushButton("✉ DM", quick);
    dmBtn->setToolTip("Private message to one station (callsign, e.g. VA2GWM or VA2GWM-7)");
    connect(dmBtn, &QPushButton::clicked, this, &MainWindow::promptNewDm);
    QPushButton *clearBtn = new QPushButton("🗑 Clear", quick);
    clearBtn->setToolTip("Clear the messages shown in the current room (Ctrl+L)");
    connect(clearBtn, &QPushButton::clicked, this, &MainWindow::clearCurrentRoom);
    ql->addWidget(beaconBtn);
    ql->addWidget(mapBtn);
    ql->addWidget(joinBtn);
    ql->addWidget(dmBtn);
    ql->addWidget(clearBtn);
    menuBar()->setCornerWidget(quick, Qt::TopRightCorner);
}

void MainWindow::sendMesh(bool urgent)
{
    // One window: the station (known ones offered, typed ones accepted) and
    // the message. Normal: it goes to that station's room, which picks the
    // way (direct / via a relay / mesh). URGENT: flooded to everyone, as before.
    QDialog dlg(this);
    dlg.setWindowTitle(urgent ? "Send URGENT via mesh (Emergency)" : "Send a message");
    QVBoxLayout *lay = new QVBoxLayout(&dlg);
    QFormLayout *form = new QFormLayout();
    QComboBox *to = new QComboBox(&dlg);
    to->setEditable(true);
    to->addItems(knownStations());
    to->setCurrentText(isRoomTab(activeChannelKey()) ? QString() : activeChannelKey());
    to->setMinimumWidth(220);
    QLineEdit *msg = new QLineEdit(&dlg);
    msg->setPlaceholderText("Message");
    msg->setMinimumWidth(380);
    form->addRow("Station:", to);
    form->addRow("Message:", msg);
    lay->addLayout(form);
    QLabel *hint = new QLabel(urgent ? "URGENT: relayed by every station (Emergency lane)."
                                     : "Opens the station's room; the way (direct, via a relay, or the mesh) "
                                       "is chosen for you.", &dlg);
    hint->setWordWrap(true);
    hint->setStyleSheet("color: #888;");
    lay->addWidget(hint);
    QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    bb->button(QDialogButtonBox::Ok)->setText(urgent ? "Send URGENT" : "Send");
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    msg->setFocus();
    if (to->currentText().isEmpty()) to->setFocus();
    if (dlg.exec() != QDialog::Accepted) return;

    const QString dest = to->currentText().trimmed().toUpper();
    const QString text = msg->text().trimmed();
    static const QRegularExpression re("^[A-Z0-9]{1,6}(-([0-9]|1[0-5]))?$");
    if (!re.match(dest).hasMatch()) {
        appendSystem(activeChannelKey(), QString("Invalid callsign '%1'.").arg(dest));
        return;
    }
    if (text.isEmpty()) return;

    if (!urgent) {                         // the room: way chosen there
        openDmTo(dest);
        sendDmText(dest, text);
        return;
    }
    QJsonObject cmd;
    cmd.insert("type", "mesh");
    cmd.insert("dest", dest);
    cmd.insert("text", text);
    cmd.insert("urgent", true);
    engineCommand(cmd);
    ensureTab(dest, dest, /*closable=*/true);
    appendMessage(dest, m_me.isEmpty() ? "me" : m_me, text,
                  QDateTime::currentDateTime().toString("HH:mm:ss") + " · via mesh · URGENT", /*mine=*/true);
    if (m_logs.contains(dest)) m_tabs->setCurrentWidget(m_logs.value(dest));
    setStatus(QString("⚠ URGENT Mesh → %1 …").arg(dest), "#6cb6ff");
}

bool MainWindow::gpsFixFresh() const
{
    return m_gpsFixTime.isValid() && m_gpsFixTime.secsTo(QDateTime::currentDateTime()) < 120;
}

void MainWindow::updateGpsLabel()
{
    if (!m_gpsLabel) return;
    const QString grid = myGrid();
    if (gpsFixFresh()) {
        m_gpsLabel->setText(QString("📍 %1  ·  GPS live  (%2, %3)")
                                .arg(grid)
                                .arg(m_gpsLat, 0, 'f', 4).arg(m_gpsLon, 0, 'f', 4));
        m_gpsLabel->setStyleSheet("color: " + Mesh25Theme::accent() + "; font-size: 11px;");   // green = live
    } else if (!grid.isEmpty()) {
        m_gpsLabel->setText(QString("📍 %1  ·  manual grid (no GPS fix)").arg(grid));
        m_gpsLabel->setStyleSheet("color: #888; font-size: 11px;");
    } else {
        m_gpsLabel->setText("📍 no position (set a grid in your profile, or wait for GPS)");
        m_gpsLabel->setStyleSheet("color: #cc8844; font-size: 11px;");
    }
}

void MainWindow::connectGpsd()
{
    if (!m_gpsd) {
        m_gpsd = new QTcpSocket(this);
        connect(m_gpsd, &QTcpSocket::connected, this, [this]() {
            m_gpsd->write("?WATCH={\"enable\":true,\"json\":true}\n");
        });
        connect(m_gpsd, &QTcpSocket::readyRead, this, [this]() {
            m_gpsdBuf += m_gpsd->readAll();
            int nl;
            while ((nl = m_gpsdBuf.indexOf('\n')) >= 0) {
                const QByteArray line = m_gpsdBuf.left(nl);
                m_gpsdBuf.remove(0, nl + 1);
                const QJsonObject o = QJsonDocument::fromJson(line).object();
                if (o.value("class").toString() == "TPV"
                    && o.contains("lat") && o.contains("lon")
                    && o.value("mode").toInt(0) >= 2) {       // 2 = 2D, 3 = 3D fix
                    m_gpsLat = o.value("lat").toDouble();
                    m_gpsLon = o.value("lon").toDouble();
                    m_gpsFixTime = QDateTime::currentDateTime();
                    updateGpsLabel();
                    // GPS fix state changed while beaconing → re-start so the
                    // bridge switches between adaptive and aligned-slot timing.
                    if (m_beaconEnabled && gpsFixFresh() != m_beaconUsedGps)
                        startBeaconIfEnabled();
                }
            }
        });
        auto reconnect = [this]() {
            QTimer::singleShot(5000, this, [this]() { connectGpsd(); });
        };
        connect(m_gpsd, &QTcpSocket::disconnected, this, reconnect);
        connect(m_gpsd, &QAbstractSocket::errorOccurred, this,
                [reconnect](QAbstractSocket::SocketError) { reconnect(); });
    }
    if (m_gpsd->state() == QAbstractSocket::UnconnectedState)
        m_gpsd->connectToHost("localhost", 2947);
}

QString MainWindow::myGrid() const
{
    // Prefer a LIVE gpsd fix (precise, great for a mobile) over the hand-typed
    // grid. gpsd is fed by whatever GPS source the station has (HT via the GPS
    // monitor, USB puck, phone…).
    if (gpsFixFresh())
        return Geo::latLonToGrid(m_gpsLat, m_gpsLon);

    // Fallback from user.json: precise lat/lon (if the operator entered them in
    // the Dashboard profile) beat the coarse hand-typed grid.
    const QString path = QDir::homePath() + "/.config/liaisonos/user.json";
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        f.close();
        if (o.contains("lat") && o.contains("lon"))
            return Geo::latLonToGrid(o.value("lat").toDouble(), o.value("lon").toDouble());
        return o.value("grid").toString().trimmed();
    }
    return QString();
}

bool MainWindow::myPreciseLatLon(double &lat, double &lon) const
{
    if (gpsFixFresh()) {
        lat = m_gpsLat; lon = m_gpsLon;
        return lat != 0.0 || lon != 0.0;       // exact 0,0 = no real fix
    }
    QFile f(QDir::homePath() + "/.config/liaisonos/user.json");
    if (f.open(QIODevice::ReadOnly)) {
        const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        if (o.contains("lat") && o.contains("lon")) {
            lat = o.value("lat").toDouble();
            lon = o.value("lon").toDouble();
            // Keys present but null/0/unparseable (toDouble -> 0.0) is a
            // profile WITHOUT a position: saying "precise 0,0" here put the
            // station at null island on every map in the net.
            return (lat != 0.0 || lon != 0.0)
                   && lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0;
        }
    }
    return false;
}

bool MainWindow::myLatLon(double &lat, double &lon) const
{
    if (myPreciseLatLon(lat, lon)) return true;
    return Geo::gridToLatLon(myGrid(), lat, lon);
}

NetMapWindow *MainWindow::createNetWindow(const QString &memKey)
{
    // No parent → the WM treats it as a fully independent window (not
    // "transient for" the main window), so it won't stay pinned on top and
    // can be moved/sent behind — important on a small tablet.
    NetMapWindow *w = new NetMapWindow(nullptr);
    WindowMemory::attach(w, memKey);
    w->setAttribute(Qt::WA_QuitOnClose, false);   // closing it won't quit the app
    connect(w, &NetMapWindow::refreshRequested, this, &MainWindow::pushNetMap);
    connect(w, &NetMapWindow::stationActivated, this, [this](const QString &c) {
        if (!c.isEmpty() && c != m_me) openDmTo(c);   // don't DM yourself
    });
    connect(w, &NetMapWindow::mailRequested, this, [this](const QString &c) {
        if (c.isEmpty()) return;
        MailWindow *m = mailbox();
        m->show(); m->raise(); m->activateWindow();
        m->openCompose(c);                            // compose addressed to this station
    });
    // SAR objects: the map places/deletes, the ENGINE owns the store,
    // the broadcast, and the net-wide tombstone.
    connect(w, &NetMapWindow::objectAdded, this,
            [this](const QString &cat, const QString &typ,
                   double lat, double lon, const QString &notes) {
        // "objtype", not "type" — "type" is the command selector itself.
        sendCmd(QJsonObject{ {"type", "object-add"}, {"category", cat},
                             {"objtype", typ}, {"lat", lat}, {"lon", lon},
                             {"notes", notes} });
    });
    connect(w, &NetMapWindow::objectDeleted, this, [this](const QString &id) {
        sendCmd(QJsonObject{ {"type", "object-del"}, {"id", id} });
    });
    w->setObjects(m_mapObjects);                      // whatever arrived before it opened
    return w;
}

// Network ▸ Network map: the who-hears-whom GRAPH, nothing else — the
// geographic map has its own window on the main-view Map button.
void MainWindow::openNetworkMap()
{
    if (!m_netmap) {
        m_netmap = createNetWindow("netmap");
        m_netmap->setFixedMode(false);
    }
    applyThemeToCompanions();   // match the current Dark/Light theme
    m_netmap->show(); m_netmap->raise(); m_netmap->activateWindow();
    pushNetMap();
}

// Main-view Map button: the geographic SAR map (tiles, trails, objects, grid).
void MainWindow::openMapView()
{
    if (!m_mapWin) {
        m_mapWin = createNetWindow("mapview");
        m_mapWin->setFixedMode(true);
    }
    applyThemeToCompanions();   // match the current Dark/Light theme
    m_mapWin->show(); m_mapWin->raise(); m_mapWin->activateWindow();
    pushNetMap();
}

void MainWindow::pushNetMap()
{
    if (!m_netmap && !m_mapWin) return;   // feeds BOTH the graph and map windows
    QVector<NetMapWindow::Node> nodes;

    // Self node (from our own grid).
    NetMapWindow::Node self;
    self.call = m_me.isEmpty() ? "me" : m_me;
    self.me = true;
    self.grid = myGrid();
    self.lastHeard = QDateTime::currentMSecsSinceEpoch();
    double la, lo;
    if (myLatLon(la, lo)) { self.hasPos = true; self.lat = la; self.lon = lo; }
    // Our direct neighbors = everyone currently in the roster.
    self.neighbors = m_stations.keys();
    nodes.append(self);

    for (auto it = m_stations.constBegin(); it != m_stations.constEnd(); ++it) {
        NetMapWindow::Node n;
        n.call = it.key();
        n.grid = knownGrid(it.key());
        n.neighbors = it.value().neighbors;
        n.lastHeard = it.value().lastHeard.toMSecsSinceEpoch();
        if (Geo::posToLatLon(n.grid, la, lo)) { n.hasPos = true; n.lat = la; n.lon = lo; }
        else {
            // Heard only through a relay: its own beacon (the only grid source)
            // never reaches us. List who hears it so the map can pin it beside
            // its relay instead of leaving it off the map.
            for (auto o = m_stations.constBegin(); o != m_stations.constEnd(); ++o)
                if (o.key() != it.key() && o.value().neighbors.contains(it.key(), Qt::CaseInsensitive))
                    n.via << o.key();
        }
        nodes.append(n);
    }
    // The second hop: stations our neighbours hear (their beacons) that we do
    // not hear ourselves - the net we are part of, not only our direct links.
    QMap<QString, NetMapWindow::Node> hidden;
    for (auto it = m_stations.constBegin(); it != m_stations.constEnd(); ++it)
        for (const QString &nb : it.value().neighbors) {
            if (nb.isEmpty() || nb == m_me || m_stations.contains(nb)) continue;
            NetMapWindow::Node &h = hidden[nb];
            h.call = nb;
            h.twoHop = true;
            if (!h.via.contains(it.key())) h.via << it.key();
            h.lastHeard = qMax(h.lastHeard, it.value().lastHeard.toMSecsSinceEpoch());
        }
    for (NetMapWindow::Node h : hidden) {
        h.grid = knownGrid(h.call);
        if (Geo::posToLatLon(h.grid, la, lo)) { h.hasPos = true; h.lat = la; h.lon = lo; }
        nodes.append(h);
    }
    // Beyond two hops: stations known only from beacon gossip (field 4) — no
    // neighbour of ours lists them, but the net told us where they are. A
    // position that crossed N relays deserves a pin like any other.
    for (auto g = m_reportedGrid.constBegin(); g != m_reportedGrid.constEnd(); ++g) {
        if (g.key() == m_me || m_stations.contains(g.key()) || hidden.contains(g.key()))
            continue;
        NetMapWindow::Node n;
        n.call = g.key();
        n.grid = g.value();
        n.twoHop = true;                     // same "reached through the net" style
        if (!Geo::posToLatLon(n.grid, la, lo)) continue;
        n.hasPos = true; n.lat = la; n.lon = lo;
        nodes.append(n);
    }
    // APRS guests ride along separately (PLAN-aprs.md): the map draws them
    // as yellow diamonds, the graph never sees them at all.
    QVector<NetMapWindow::Node> guests;
    for (auto it = m_aprsStations.constBegin(); it != m_aprsStations.constEnd(); ++it) {
        if (m_stations.contains(it.key())) continue;   // a mesh member outranks its echo
        NetMapWindow::Node g;
        g.call = it.key();
        g.aprs = true;
        g.hasPos = true;
        g.lat = it.value().value("lat").toDouble();
        g.lon = it.value().value("lon").toDouble();
        g.lastHeard = it.value().value("ms").toLongLong();
        g.note = it.value().value("comment").toString();
        guests.append(g);
    }
    if (m_netmap) { m_netmap->setAprsStations(guests); m_netmap->setData(nodes); }
    if (m_mapWin) { m_mapWin->setAprsStations(guests); m_mapWin->setData(nodes); }
}

// ---- Remote head (PLAN-socket-protocol.md phase 1, watch-only) -------------

// The roster as a head sees it: every station of m_stations plus the
// gossip-only ones (m_reportedGrid) — the same population the map draws.
QJsonArray MainWindow::remoteStationsJson() const
{
    QJsonArray arr;
    double la = 0, lo = 0;
    for (auto it = m_stations.constBegin(); it != m_stations.constEnd(); ++it) {
        QJsonObject o;
        o.insert("call", it.key());
        const QString g = knownGrid(it.key());
        if (!g.isEmpty()) o.insert("grid", g);
        if (!it.value().comment.isEmpty()) o.insert("comment", it.value().comment);
        if (!it.value().neighbors.isEmpty())
            o.insert("neighbors", QJsonArray::fromStringList(it.value().neighbors));
        o.insert("heard", it.value().lastHeard.toMSecsSinceEpoch());
        if (it.value().qrt) o.insert("qrt", true);
        if (Geo::posToLatLon(g, la, lo)) { o.insert("lat", la); o.insert("lon", lo); }
        arr.append(o);
    }
    for (auto g = m_reportedGrid.constBegin(); g != m_reportedGrid.constEnd(); ++g) {
        if (g.key() == m_me || m_stations.contains(g.key())) continue;
        QJsonObject o;
        o.insert("call", g.key());
        o.insert("grid", g.value());
        o.insert("reported", true);    // known through the net, never heard here
        if (Geo::posToLatLon(g.value(), la, lo)) { o.insert("lat", la); o.insert("lon", lo); }
        arr.append(o);
    }
    return arr;
}

// Everything a head needs the moment it signs in: who we are, the channel
// state, the roster, and the last 50 lines of every open tab — enough to walk
// in on a conversation. After this, live events keep it current.
QJsonObject MainWindow::remoteSnapshot()
{
    QJsonObject snap;
    snap.insert("proto", RemoteHead::kProto);
    snap.insert("me", m_me);
    snap.insert("grid", myGrid());
    snap.insert("mail", mailbox()->inboxJson());    // the station's inbox, to read remotely
    snap.insert("sent", mailbox()->sentJson());
    snap.insert("park", mailbox()->parkJson());
    double la = 0, lo = 0;
    if (myLatLon(la, lo)) { snap.insert("lat", la); snap.insert("lon", lo); }
    snap.insert("busy", QJsonObject{ { "state", m_paceState }, { "waiting", m_waiting } });
    snap.insert("stations", remoteStationsJson());
    QJsonArray chans;
    for (auto it = m_history.constBegin(); it != m_history.constEnd(); ++it) {
        QJsonObject ch;
        ch.insert("key", it.key());
        ch.insert("display", m_display.value(it.key(), it.key()));
        QJsonArray lines;
        const QList<Msg> &hist = it.value();
        for (int i = qMax(0, hist.size() - 50); i < hist.size(); ++i) {
            const Msg &m = hist[i];
            QJsonObject l;
            if (!m.who.isEmpty()) l.insert("who", m.who);
            l.insert("text", m.text);
            if (!m.meta.isEmpty()) l.insert("meta", m.meta);
            if (m.mine) l.insert("mine", true);
            if (m.system) l.insert("system", true);
            if (m.seq > 0) { l.insert("seq", m.seq); l.insert("day", m.day); }
            if (m.at > 0) l.insert("at", m.at);
            lines.append(l);
        }
        ch.insert("lines", lines);
        chans.append(ch);
    }
    snap.insert("channels", chans);
    return snap;
}

// Roster changes arrive in bursts (one beacon updates several stations, the
// age timer sweeps every 30 s): collapse them into one full-roster push.
// Sending the whole roster keeps the head trivial — render what arrives,
// no merge logic to get wrong on a phone.
void MainWindow::remoteRosterSoon()
{
    if (m_remoteRoster) m_remoteRoster->start();
}

// The mailbox changed (new mail, a delivery ACK, a retry, a park update):
// push the whole mailbox to the heads, debounced. Mail changes are rare, so
// a full push keeps the phone trivial — replace three lists, no delta logic.
void MainWindow::remoteMailSyncSoon()
{
    if (!m_remote) return;
    if (!m_remoteMail) {
        m_remoteMail = new QTimer(this);
        m_remoteMail->setSingleShot(true);
        m_remoteMail->setInterval(500);
        connect(m_remoteMail, &QTimer::timeout, this, [this]() {
            if (!m_mail) return;
            m_remote->broadcast("mailsync", QJsonObject{
                { "inbox", m_mail->inboxJson() },
                { "sent",  m_mail->sentJson() },
                { "park",  m_mail->parkJson() } });
        });
    }
    if (!m_remoteMail->isActive()) m_remoteMail->start();
}

void MainWindow::openRemoteAccess()
{
    QSettings s;
    QDialog dlg(this);
    dlg.setWindowTitle("Mesh25 — Remote access");
    dlg.setStyleSheet(companionStyle());
    QVBoxLayout *lay = new QVBoxLayout(&dlg);
    QLabel *info = new QLabel(
        "A remote head (the phone app, or any protocol-1 client) can watch this "
        "station from anywhere: roster, rooms, positions. <b>Watch-only</b> — it "
        "cannot transmit. On the LAN it connects directly; from the internet, "
        "forward the port on the ISP box to this machine. The head needs this "
        "station's address, the port and the token.", &dlg);
    info->setWordWrap(true);
    lay->addWidget(info);

    QCheckBox *on = new QCheckBox("Allow remote heads (listen on the network)", &dlg);
    on->setChecked(m_remote->isListening());
    lay->addWidget(on);

    QCheckBox *tx = new QCheckBox("Let remote heads transmit (key the radio)", &dlg);
    tx->setChecked(m_remote->allowTx());
    lay->addWidget(tx);
    connect(tx, &QCheckBox::toggled, &dlg, [this](bool v) {
        QSettings().setValue("remote/allowtx", v);
        m_remote->setAllowTx(v);
    });

    QFormLayout *form = new QFormLayout();
    QSpinBox *port = new QSpinBox(&dlg);
    port->setRange(1024, 65535);
    // the port really in use, when listening (a copy that moved to the next
    // free port shows THAT number, not the one it could not get)
    port->setValue(m_remote->isListening() ? int(m_remote->port())
                                           : int(s.value("remote/port", RemoteHead::kDefaultPort).toUInt()));
    form->addRow("Port:", port);
    QLineEdit *tok = new QLineEdit(m_remote->token(), &dlg);
    tok->setReadOnly(true);
    QPushButton *regen = new QPushButton("New token", &dlg);
    QHBoxLayout *tokRow = new QHBoxLayout();
    tokRow->addWidget(tok, 1);
    tokRow->addWidget(regen);
    form->addRow("Token:", tokRow);
    lay->addLayout(form);

    QLabel *status = new QLabel(&dlg);
    lay->addWidget(status);
    lay->addWidget(new QLabel("Connected heads:", &dlg));
    QListWidget *clients = new QListWidget(&dlg);
    clients->setFixedHeight(90);
    lay->addWidget(clients);

    QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::close);

    auto refresh = [this, status, clients]() {
        const int n = m_remote->clientCount();
        if (m_remote->isListening())
            status->setText(QString("<span style='color:" + Mesh25Theme::accent() + "'>Listening on port %1 — "
                                    "%2 head%3 connected</span>")
                                .arg(m_remote->port()).arg(n).arg(n == 1 ? "" : "s"));
        else
            status->setText("<span style='color:#cc4444'>Remote access is off</span>");
        clients->clear();
        clients->addItems(m_remote->clientList());
    };
    auto apply = [this, on, port, status, refresh]() {
        QSettings st;
        // Nothing changed (the port box merely lost focus): the server is NOT
        // stopped and restarted - that dropped every connected phone.
        if (on->isChecked() == m_remote->isListening()
                && (!on->isChecked() || quint16(port->value()) == m_remote->port())) {
            st.setValue("remote/enabled", on->isChecked());
            refresh();
            return;
        }
        st.setValue("remote/enabled", on->isChecked());
        st.setValue("remote/port", port->value());
        m_remote->stop();
        if (on->isChecked() && !m_remote->start(quint16(port->value()))) {
            status->setText(QString("<span style='color:#cc4444'>Port %1 refused: %2. Remote access is OFF - "
                                    "choose another port.</span>")
                                .arg(port->value()).arg(m_remote->lastError()));
            return;
        }
        refresh();
    };
    connect(on, &QCheckBox::toggled, &dlg, apply);
    connect(port, &QSpinBox::editingFinished, &dlg, apply);
    connect(regen, &QPushButton::clicked, &dlg, [this, tok]() {
        tok->setText(m_remote->regenerateToken());
    });
    connect(m_remote, &RemoteHead::clientsChanged, &dlg, refresh);

    refresh();
    dlg.exec();
}

// Give the ATAK bridge the same picture the remote heads get: every heard
// station with its position, plus this station.
void MainWindow::feedCot()
{
    if (!m_cot) return;
    m_cot->setStations(remoteStationsJson().toVariantList());
    QVariantMap me;
    if (!m_me.isEmpty() && !m_me.startsWith("N0CALL")) {
        double la = 0, lo = 0;
        me.insert("call", m_me);
        if (myLatLon(la, lo)) { me.insert("lat", la); me.insert("lon", lo); }
        me.insert("grid", myGrid());
        me.insert("hasFix", gpsFixFresh());
    }
    m_cot->setLocal(me);
}

// The per-device setup, spelled out with this station's real addresses so the
// operator can read it straight into the tablet.
QString MainWindow::atakInstructionsHtml() const
{
    QStringList ips;
    const auto addrs = QNetworkInterface::allAddresses();
    for (const QHostAddress &a : addrs)
        if (a.protocol() == QAbstractSocket::IPv4Protocol && !a.isLoopback())
            ips << a.toString();
    const int port = QSettings().value("atak/port", CotBridge::kDefaultPort).toInt();
    return QString(
        "1. Copy <b>mesh25-truststore.p12</b> and <b>mesh25-client.p12</b> from the "
        "folder above onto the device.<br>"
        "2. In ATAK: Settings ▸ Network Connections ▸ add a server — address "
        "<b>%1</b>, port <b>%2</b>, protocol <b>SSL</b>.<br>"
        "3. In the server's <i>Advanced Options</i>, uncheck <i>Use default SSL/TLS "
        "certificates</i>, then import the truststore and the client certificate "
        "from step 1 (password <b>atakatak</b>).<br>"
        "4. Leave <i>Use Authentication</i> and <i>Enroll for Client Certificate</i> "
        "unchecked. If a credentials dialog pops up anyway, press <b>Cancel</b> — "
        "the connection goes green without it.")
        .arg(ips.isEmpty() ? QStringLiteral("this station's LAN IP") : ips.join("</b> or <b>"),
             QString::number(port));
}

// Station ▸ ATAK / TAK devices…: Mesh25 as a local TAK server. Turning it on
// walks the operator through the one-time certificate export: pick a folder,
// the two p12 files land there, and the steps for each device are on screen.
void MainWindow::openAtakDialog()
{
    QSettings s;
    QDialog dlg(this);
    dlg.setWindowTitle("Mesh25 — ATAK / TAK devices");
    dlg.setStyleSheet(companionStyle());
    // The content (intro + form + the numbered ATAK steps) is taller than a 7"
    // field screen: everything but the Close button lives in a scroll area.
    QVBoxLayout *outer = new QVBoxLayout(&dlg);
    QScrollArea *scroll = new QScrollArea(&dlg);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    QWidget *body = new QWidget(scroll);
    QVBoxLayout *lay = new QVBoxLayout(body);
    QLabel *info = new QLabel(
        "Mesh25 hosts a local <b>TAK server</b>: ATAK/WinTAK devices on the LAN "
        "connect to this station and see every Mesh25 station on their map, with "
        "the room chat as GeoChat. What their operator types in <i>All Chat Rooms</i> "
        "goes on the air as this station's own signed messages.", &dlg);
    info->setWordWrap(true);
    lay->addWidget(info);

    QCheckBox *on = new QCheckBox("Host a TAK server (listen on the network)", &dlg);
    on->setChecked(m_cot->enabled());
    lay->addWidget(on);

    QFormLayout *form = new QFormLayout();
    QSpinBox *port = new QSpinBox(&dlg);
    port->setRange(1024, 65535);
    port->setValue(int(s.value("atak/port", CotBridge::kDefaultPort).toUInt()));
    form->addRow("Port:", port);
    QLineEdit *dir = new QLineEdit(s.value("atak/dir").toString(), &dlg);
    dir->setReadOnly(true);
    dir->setPlaceholderText("where the two certificate files are written");
    QPushButton *browse = new QPushButton("Browse…", &dlg);
    QHBoxLayout *dirRow = new QHBoxLayout();
    dirRow->addWidget(dir, 1);
    dirRow->addWidget(browse);
    form->addRow("Certificates folder:", dirRow);
    lay->addLayout(form);

    QPushButton *exp = new QPushButton("Export the two certificate files now", &dlg);
    lay->addWidget(exp);

    QLabel *expStatus = new QLabel(&dlg);
    expStatus->setWordWrap(true);
    lay->addWidget(expStatus);

    QLabel *listenLbl = new QLabel(&dlg);
    listenLbl->setWordWrap(true);
    lay->addWidget(listenLbl);

    lay->addWidget(new QLabel("<b>On each ATAK device (once):</b>", &dlg));
    QLabel *setup = new QLabel(atakInstructionsHtml(), &dlg);
    setup->setWordWrap(true);
    setup->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lay->addWidget(setup);

    lay->addStretch(1);
    scroll->setWidget(body);
    outer->addWidget(scroll, 1);
    QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    outer->addWidget(bb);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::close);
    // Fit the 7" field screens (1280x800 minus panel): never taller than what
    // the screen offers; the scroll area absorbs the rest.
    const QRect avail = QGuiApplication::primaryScreen()
                            ? QGuiApplication::primaryScreen()->availableGeometry()
                            : QRect(0, 0, 1280, 800);
    dlg.resize(640, qMin(760, avail.height() - 60));

    auto pickDir = [this, dir]() -> bool {
        const QString d = QFileDialog::getExistingDirectory(this,
            "Folder for the ATAK certificate files",
            dir->text().isEmpty() ? QDir::homePath() : dir->text());
        if (d.isEmpty()) return false;
        dir->setText(d);
        QSettings().setValue("atak/dir", d);
        TakIdentity::setExportDir(d);
        return true;
    };
    auto doExport = [dir, expStatus, pickDir]() -> bool {
        if (dir->text().isEmpty() && !pickDir()) {
            expStatus->setText("<span style='color:#cc4444'>Pick a folder first — the "
                               "devices need these two files.</span>");
            return false;
        }
        QString e1, e2;
        const QString t = TakIdentity::exportTruststore(&e1);
        const QString c = t.isEmpty() ? QString() : TakIdentity::exportClientCert(&e2);
        if (t.isEmpty() || c.isEmpty()) {
            expStatus->setText("<span style='color:#cc4444'>Export failed: "
                               + (t.isEmpty() ? e1 : e2).toHtmlEscaped() + "</span>");
            return false;
        }
        expStatus->setText("<span style='color:" + Mesh25Theme::accent() + "'>Exported:</span><br>"
                           + t.toHtmlEscaped() + "<br>" + c.toHtmlEscaped());
        return true;
    };
    auto refresh = [this, listenLbl, port, setup]() {
        const int n = m_cot->clientCount();
        if (m_cot->isListening())
            listenLbl->setText(QString("<span style='color:" + Mesh25Theme::accent() + "'>TAK server listening on "
                                       "port %1 — %2 device%3 connected</span>")
                                   .arg(m_cot->port()).arg(n).arg(n == 1 ? "" : "s"));
        else
            listenLbl->setText("<span style='color:#cc4444'>The TAK server is off</span>");
        QSettings st;
        st.setValue("atak/port", port->value());    // keep the steps' text honest
        setup->setText(atakInstructionsHtml());
    };
    auto apply = [this, on, port, doExport, refresh]() {
        QSettings st;
        st.setValue("atak/enabled", on->isChecked());
        st.setValue("atak/port", port->value());
        m_cot->setEnabled(false);
        m_cot->setPort(port->value());
        if (on->isChecked()) {
            doExport();                 // first activation: folder, files, steps
            m_cot->setEnabled(true);
        }
        refresh();
    };
    connect(on, &QCheckBox::toggled, &dlg, apply);
    connect(port, &QSpinBox::editingFinished, &dlg, apply);
    connect(browse, &QPushButton::clicked, &dlg, pickDir);
    connect(exp, &QPushButton::clicked, &dlg, doExport);
    connect(m_cot, &CotBridge::clientsChanged, &dlg, refresh);

    refresh();
    dlg.exec();
}

void MainWindow::refreshClusterLabels()
{
    if (m_clusterStatusLbl) {
        const QString s = m_remote->peerStatus();
        m_clusterStatusLbl->setText(
            s == "linked" ? "<span style='color:" + Mesh25Theme::accent() + "'>Cluster link UP — one station, two bands</span>"
            : s == "off"  ? "<span style='color:#cc4444'>No cluster link</span>"
                          : QString("<span style='color:" + Mesh25Theme::accent() + "'>%1</span>").arg(s.toHtmlEscaped()));
    }
    if (m_clusterCountLbl)
        m_clusterCountLbl->setText(QString("Frames bridged onto this band: %1").arg(m_clusterBridged));
}

void MainWindow::openCluster()
{
    QSettings s;
    QDialog dlg(this);
    dlg.setWindowTitle("Mesh25 — Cluster");
    dlg.setStyleSheet(companionStyle());
    QVBoxLayout *lay = new QVBoxLayout(&dlg);
    QLabel *info = new QLabel(
        "Join this Mesh25 to the one on the OTHER rig: two bands become ONE "
        "station — every station visible on both, every message flowing across. "
        "Both instances must run the SAME callsign-SSID. Set this up on ONE side "
        "only; the other side just needs Remote access listening (its port and "
        "token go below).", &dlg);
    info->setWordWrap(true);
    lay->addWidget(info);

    QCheckBox *on = new QCheckBox("Join as a cluster (connect to the other instance)", &dlg);
    on->setChecked(s.value("cluster/enabled", false).toBool());
    lay->addWidget(on);

    QFormLayout *form = new QFormLayout();
    QLineEdit *host = new QLineEdit(s.value("cluster/host").toString(), &dlg);
    host->setPlaceholderText("other instance's IP (e.g. 192.168.0.135)");
    form->addRow("Address:", host);
    QSpinBox *port = new QSpinBox(&dlg);
    port->setRange(1024, 65535);
    port->setValue(int(s.value("cluster/port", RemoteHead::kDefaultPort).toUInt()));
    form->addRow("Port:", port);
    QLineEdit *tok = new QLineEdit(s.value("cluster/token").toString(), &dlg);
    tok->setPlaceholderText("the OTHER station's token (its Remote access dialog)");
    form->addRow("Token:", tok);
    lay->addLayout(form);

    m_clusterStatusLbl = new QLabel(&dlg);
    m_clusterCountLbl  = new QLabel(&dlg);
    lay->addWidget(m_clusterStatusLbl);
    lay->addWidget(m_clusterCountLbl);

    QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::close);

    auto apply = [this, on, host, port, tok]() {
        QSettings st;
        st.setValue("cluster/enabled", on->isChecked());
        st.setValue("cluster/host", host->text().trimmed());
        st.setValue("cluster/port", port->value());
        st.setValue("cluster/token", tok->text().trimmed().toUpper());
        if (on->isChecked() && !host->text().trimmed().isEmpty())
            m_remote->connectPeer(host->text().trimmed(), quint16(port->value()),
                                  tok->text().trimmed().toUpper());
        else
            m_remote->disconnectPeer();
        refreshClusterLabels();
    };
    connect(on, &QCheckBox::toggled, &dlg, apply);
    connect(host, &QLineEdit::editingFinished, &dlg, [on, apply]() { if (on->isChecked()) apply(); });
    connect(tok,  &QLineEdit::editingFinished, &dlg, [on, apply]() { if (on->isChecked()) apply(); });
    connect(port, &QSpinBox::editingFinished,  &dlg, [on, apply]() { if (on->isChecked()) apply(); });
    connect(&dlg, &QObject::destroyed, this, [this]() {
        m_clusterStatusLbl = nullptr;
        m_clusterCountLbl = nullptr;
    });

    refreshClusterLabels();
    dlg.exec();
    m_clusterStatusLbl = nullptr;            // dlg is on the stack: clear on the way out
    m_clusterCountLbl = nullptr;
}

// A parentless, themed, scrollable rich-text window (Help + About share it).
void MainWindow::showDocWindow(const QString &title, const QString &html)
{
    QDialog *w = new QDialog(nullptr);
    w->setAttribute(Qt::WA_DeleteOnClose, true);
    w->setAttribute(Qt::WA_QuitOnClose, false);
    w->setWindowFlags(Qt::Window);                    // independent window (7" tablet)
    w->setWindowTitle(title);
    w->setStyleSheet(companionStyle());               // match the current Dark/Light theme

    QVBoxLayout *lay = new QVBoxLayout(w);
    QTextBrowser *tb = new QTextBrowser(w);
    tb->setOpenExternalLinks(true);                   // links (ChatterVox repo, QRZ…) → browser
    tb->setStyleSheet("background: transparent; border: none;");
    tb->setHtml(html);
    lay->addWidget(tb, 1);

    QHBoxLayout *bar = new QHBoxLayout();
    bar->addStretch(1);
    QPushButton *close = new QPushButton("Close / Fermer", w);
    connect(close, &QPushButton::clicked, w, &QDialog::close);
    bar->addWidget(close);
    lay->addLayout(bar);

    // Comfortable size, centred, clamped to the screen (small displays).
    int ww = 720, wh = 620;
    if (QScreen *s = QGuiApplication::primaryScreen()) {
        const QRect a = s->availableGeometry();
        ww = std::min(ww, a.width() - 40);
        wh = std::min(wh, a.height() - 40);
    }
    w->resize(ww, wh);
    w->show(); w->raise(); w->activateWindow();
}

void MainWindow::openHelp()
{
    const QString accent = Mesh25Theme::accent();
    const QString html = QString(
        "<div style='font-size:13px; line-height:1.45;'>"
        "<h2 style='color:%1;'>Mesh25 — Quick guide</h2>"
        "<p><i>Scroll down for the French version · Voir plus bas pour le français.</i></p>"

        "<h3 style='color:%1;'>What's new in 1.1 (LiaisonOS 2.4.9)</h3>"
        "<ul>"
        "<li><b>No more silently lost lines.</b> Every line now carries a number for its "
        "station and room (shown after the time: <i>13:25:42 · #67</i>). When one goes "
        "missing you see <i>⋯ message #2 from VA2GWM missing — requesting…</i>; Mesh25 asks "
        "for it on its own, and it drops into its place in <i>italics</i> with an orange "
        "<b>late</b> mark. Any station that has it can resend it — the author's signature "
        "still proves who wrote it.</li>"
        "<li><b>SMA#n — the chat “say again”.</b> Someone asks in the room for your #67? Type "
        "<b>SMA#67</b> (also SMA-67, SMA 67, a range SMA#60-67). The line goes out again; "
        "stations that missed it fill it in, the others ignore it. <b>SMA#67 VA2GWM</b> "
        "sends VA2GWM's line from the copy you hold.</li>"
        "<li><b>QRT on close.</b> Closing Mesh25 (or stopping its mode) signs you off on the "
        "air: others see <i>VA2OPS QRT 14:32</i> in your rooms and your call grays out in "
        "their roster.</li>"
        "<li><b>A busy frequency slows down by itself.</b> Mesh25 listens before it talks, "
        "holds your line when the frequency is busy (<i>⏳ waiting</i>), sends it at a clear "
        "moment, shares the air fairly with the other stations, and speeds up again when it "
        "calms down. Several waiting lines can leave together in one frame.</li>"
        "<li><b>Flag day:</b> every station on a net must run Mesh25 1.1 — a 1.0 station "
        "shows the new line numbers as raw text.</li>"
        "</ul>"

        "<h3 style='color:%1;'>Getting started</h3>"
        "<ul>"
        "<li><b>Callsign:</b> read from your LiaisonOS operator profile. Set a grid "
        "(or get a GPS fix) so your beacons carry your location.</li>"
        "<li><b>Transport:</b> chosen by the dashboard mode — Direwolf (TCP), USB KISS "
        "TNC, or Bluetooth. Mesh25 just connects to it.</li>"
        "<li><b>Identity:</b> an Ed25519 key is generated automatically on first run and "
        "used to sign your traffic (see the Keys menu).</li>"
        "</ul>"

        "<h3 style='color:%1;'>Chat</h3>"
        "<p>The <b>CQ</b> tab is the open room; double-click a station (roster or map) to "
        "open a direct tab. Signed messages show a verification badge.</p>"
        "<ul>"
        "<li><b>Line numbers:</b> each line shows its number after the time (<i>#67</i>). "
        "Numbers count per station and per room, carry on across restarts, and start again "
        "at #1 at 00:00 UTC.</li>"
        "<li><b>Missing / late:</b> a gray <i>⋯ missing — requesting…</i> line marks a hole; "
        "the line takes its place when it arrives (<i>italics</i>, orange <b>late</b>, with "
        "the time it was said). After 3 unanswered requests it shows <i>✗ not "
        "received</i>.</li>"
        "<li><b>SMA#n:</b> type <b>SMA#67</b> to send your line #67 to the room again — the "
        "“say again” of chat. Nothing is resent unless someone asks.</li>"
        "<li><b>⏳ waiting:</b> on a busy frequency your line is held until a clear moment; "
        "the status bar says how many lines wait. <b>Esc</b> on an empty input takes the "
        "last one back. A line typed right after someone else's may wait 2–4 seconds — "
        "that's Mesh25 letting the other station finish.</li>"
        "<li><b>QRT:</b> a station that closed Mesh25 shows <i>CALL QRT hh:mm</i> and is "
        "grayed in the roster until it is heard again.</li>"
        "<li><b>Up / Down</b> in the input recalls your previous lines in that room; typing "
        "anywhere in the window goes to the input.</li>"
        "</ul>"

        "<h3 style='color:%1;'>Beacons = your location</h3>"
        "<p>A beacon broadcasts your grid + the stations you hear. <b>Beacon now</b> "
        "(Ctrl+B) sends one immediately; set interval and text in the Beacon menu. A "
        "station appears on the map as soon as its first beacon arrives.</p>"

        "<h3 style='color:%1;'>Mail &amp; parking</h3>"
        "<ul>"
        "<li><b>Mail</b> (Ctrl+M): compose, Inbox / Sent, store-and-forward over the mesh.</li>"
        "<li><b>Parking:</b> leave mail at a mailbox station for someone who is off-air; it "
        "is delivered when they are next heard. <b>Self-park</b> (park at your own call) holds "
        "it in your box and auto-delivers later — no transmission.</li>"
        "<li><b>Act as a mailbox station</b> to hold mail for others.</li>"
        "</ul>"

        "<h3 style='color:%1;'>Messages to a station, relays &amp; Pathfinder</h3>"
        "<p>Right-click a station on the left and pick <b>Message…</b> (or double-click it), or use "
        "<b>Network ▸ Send a message…</b> (Ctrl+Shift+M): its room opens, ready to type. Each message "
        "takes the best way known: <b>direct</b> when that station is known to hear you, "
        "<b>via a relay</b> when it is reached through one, or the <b>mesh</b> when no way is known yet. "
        "Every line says which way it went, and shows ⏳ until the station confirms it "
        "(✓ delivered); without a confirmation it is resent up to 3 times. "
        "<b>Send URGENT</b> floods it to every station (Emergency). <b>Pathfinder</b> (Ctrl+F) asks "
        "who can relay to a station you can't hear directly.</p>"

        "<h3 style='color:%1;'>Traceroute, range test, route health</h3>"
        "<p><b>Traceroute</b> (Ctrl+T, or right-click a station) shows the way to a station and the "
        "way back — they can differ. <b>Range test</b> sends numbered pings with your position "
        "(GPS when there is a fix); every station lists which ones it heard and how far you were, "
        "and logs them to <i>rangetest.csv</i> in this net's data folder (the Range test window shows it). "
        "<b>Route health</b>: when messages through a hop are not delivered twice, that hop is left "
        "out of the routes until it is seen working again (Learned routes ▸ Health).</p>"

        "<h3 style='color:%1;'>Audio levels (Direwolf modes)</h3>"
        "<p><b>Network ▸ Audio levels…</b> shows how loud each station's audio arrives at this receiver, "
        "as measured by Direwolf (about 50 is ideal; compare a station with the others). The station list "
        "shows it too (🔊48). Double-click a station to tell it how it arrives here — a line is prepared "
        "in its talk, you press Send. On FM the power meter says nothing about audio: this is how to set "
        "your soundcard output. Radios with a built-in KISS TNC report no level.</p>"

        "<h3 style='color:%1;'>Network map</h3>"
        "<p>Who-hears-whom (A→B: A hears B). Drag nodes, wheel to zoom, <b>Re-layout</b> to "
        "auto-spread. <b>Right-click a node</b> to chat or mail; click a station for the "
        "operator's name and location from the on-board callsign database. <b>Map</b> draws "
        "an offline basemap and <b>Tiles</b> picks the installed region — no internet "
        "needed.</p>"

        "<h3 style='color:%1;'>Keys</h3>"
        "<p>Keys are public — they authenticate a callsign, they don't hide the message. "
        "First key seen is auto-accepted (TOFU); a changed key raises an alert. Use "
        "<b>Get keys from net</b> to fetch, and verify a station by reading its fingerprint "
        "aloud.</p>"

        "<hr>"

        "<h2 style='color:%1;'>Mesh25 — Guide rapide</h2>"

        "<h3 style='color:%1;'>Nouveautés de la 1.1 (LiaisonOS 2.4.9)</h3>"
        "<ul>"
        "<li><b>Fini les lignes perdues en silence.</b> Chaque ligne porte maintenant un "
        "numéro par station et par salon (affiché après l'heure : <i>13:25:42 · #67</i>). "
        "Quand une ligne manque, vous voyez <i>⋯ message #2 from VA2GWM missing — "
        "requesting…</i> ; Mesh25 la redemande tout seul et elle reprend sa place en "
        "<i>italique</i> avec la mention orange <b>late</b>. Toute station qui l'a peut la "
        "renvoyer — la signature de l'auteur prouve toujours qui l'a écrite.</li>"
        "<li><b>SMA#n — le « répétez » du clavardage.</b> On vous demande votre #67 dans le "
        "salon ? Tapez <b>SMA#67</b> (aussi SMA-67, SMA 67, une plage SMA#60-67). La ligne "
        "repart ; les stations qui l'ont manquée la complètent, les autres l'ignorent. "
        "<b>SMA#67 VA2GWM</b> renvoie la ligne de VA2GWM à partir de votre copie.</li>"
        "<li><b>QRT à la fermeture.</b> Fermer Mesh25 (ou arrêter son mode) vous annonce "
        "QRT sur les ondes : les autres voient <i>VA2OPS QRT 14:32</i> dans vos salons et "
        "votre indicatif passe au gris dans leur liste.</li>"
        "<li><b>Une fréquence chargée ralentit d'elle-même.</b> Mesh25 écoute avant de "
        "parler, retient votre ligne quand la fréquence est occupée (<i>⏳ waiting</i>), "
        "l'envoie dans un moment libre, partage les ondes équitablement avec les autres "
        "stations et reprend son rythme quand ça se calme. Plusieurs lignes en attente "
        "peuvent partir ensemble dans une seule trame.</li>"
        "<li><b>Jour J :</b> toutes les stations d'un réseau doivent rouler Mesh25 1.1 — une "
        "station 1.0 affiche les nouveaux numéros de ligne en texte brut.</li>"
        "</ul>"

        "<h3 style='color:%1;'>Pour commencer</h3>"
        "<ul>"
        "<li><b>Indicatif :</b> lu depuis votre profil d'opérateur LiaisonOS. Indiquez un "
        "locator (ou obtenez une position GPS) pour que vos balises transmettent votre "
        "position.</li>"
        "<li><b>Transport :</b> choisi par le mode du tableau de bord — Direwolf (TCP), TNC "
        "KISS USB ou Bluetooth. Mesh25 s'y connecte automatiquement.</li>"
        "<li><b>Identité :</b> une clé Ed25519 est générée au premier lancement et sert à "
        "signer votre trafic (menu Keys).</li>"
        "</ul>"

        "<h3 style='color:%1;'>Clavardage</h3>"
        "<p>L'onglet <b>CQ</b> est le salon ouvert ; double-cliquez une station (liste ou "
        "carte) pour ouvrir un onglet direct. Les messages signés affichent un insigne de "
        "vérification.</p>"
        "<ul>"
        "<li><b>Numéros de ligne :</b> chaque ligne affiche son numéro après l'heure "
        "(<i>#67</i>). Les numéros comptent par station et par salon, continuent d'un "
        "redémarrage à l'autre et repartent à #1 à 00 h 00 UTC.</li>"
        "<li><b>Manquante / en retard :</b> une ligne grise <i>⋯ missing — requesting…</i> "
        "marque un trou ; la ligne prend sa place à son arrivée (<i>italique</i>, mention "
        "orange <b>late</b>, avec l'heure où elle a été dite). Après 3 demandes sans réponse, "
        "elle affiche <i>✗ not received</i>.</li>"
        "<li><b>SMA#n :</b> tapez <b>SMA#67</b> pour renvoyer votre ligne #67 au salon — le "
        "« répétez » du clavardage. Rien n'est renvoyé si personne ne le demande.</li>"
        "<li><b>⏳ waiting :</b> sur une fréquence chargée, votre ligne attend un moment "
        "libre ; la barre d'état indique combien de lignes attendent. <b>Échap</b> dans un "
        "champ vide reprend la dernière. Une ligne tapée juste après celle d'un autre peut "
        "attendre 2 à 4 secondes — Mesh25 laisse l'autre station terminer.</li>"
        "<li><b>QRT :</b> une station qui a fermé Mesh25 affiche <i>CALL QRT hh:mm</i> et "
        "reste grisée dans la liste jusqu'à ce qu'on l'entende de nouveau.</li>"
        "<li><b>Haut / Bas</b> dans le champ de saisie rappelle vos lignes précédentes de ce "
        "salon ; taper n'importe où dans la fenêtre écrit dans le champ.</li>"
        "</ul>"

        "<h3 style='color:%1;'>Balises = votre position</h3>"
        "<p>Une balise diffuse votre locator et les stations que vous entendez. <b>Beacon "
        "now</b> (Ctrl+B) en envoie une tout de suite ; réglez l'intervalle et le texte dans "
        "le menu Beacon. Une station apparaît sur la carte dès sa première balise.</p>"

        "<h3 style='color:%1;'>Courriel et mise en attente</h3>"
        "<ul>"
        "<li><b>Courriel</b> (Ctrl+M) : rédaction, Boîte de réception / Envoyés, stockage-et-"
        "retransmission sur le mesh.</li>"
        "<li><b>Mise en attente :</b> laissez un courriel chez une station boîte-aux-lettres "
        "pour un correspondant hors des ondes ; il est livré dès qu'on l'entend. "
        "L'<b>auto-attente</b> (à votre propre indicatif) le garde dans votre boîte et le "
        "livre plus tard — sans transmission.</li>"
        "<li><b>Agir comme station boîte-aux-lettres</b> pour retenir le courriel des autres.</li>"
        "</ul>"

        "<h3 style='color:%1;'>Messages à une station, relais et Pathfinder</h3>"
        "<p>Clic droit sur une station à gauche puis <b>Message…</b> (ou double-clic), ou "
        "<b>Network ▸ Send a message…</b> (Ctrl+Maj+M) : son salon s'ouvre, prêt à écrire. Chaque "
        "message prend le meilleur chemin connu : <b>direct</b> quand on sait que cette station vous "
        "entend, <b>par un relais</b> quand elle est jointe à travers lui, ou le <b>mesh</b> quand "
        "aucun chemin n'est encore connu. Chaque ligne indique son chemin et affiche ⏳ jusqu'à la "
        "confirmation de la station (✓ livré) ; sans confirmation, elle est renvoyée jusqu'à 3 fois. "
        "<b>Send URGENT</b> la diffuse par toutes les stations (urgence). <b>Pathfinder</b> (Ctrl+F) "
        "demande qui peut relayer vers une station hors de portée directe.</p>"

        "<h3 style='color:%1;'>Traceroute, test de portée, santé des routes</h3>"
        "<p><b>Traceroute</b> (Ctrl+T, ou clic droit sur une station) montre le chemin vers une "
        "station et le chemin du retour — ils peuvent différer. <b>Range test</b> envoie des pings "
        "numérotés avec votre position (GPS si disponible) ; chaque station liste ceux qu'elle a "
        "reçus et la distance, et les note dans <i>rangetest.csv</i>, dans le dossier de données de ce réseau (affiché dans la fenêtre Range test). "
        "<b>Santé des routes</b> : quand deux messages par un saut ne sont pas livrés, ce saut est "
        "retiré des routes jusqu'à ce qu'il fonctionne de nouveau (Learned routes ▸ Health).</p>"

        "<h3 style='color:%1;'>Niveaux audio (modes Direwolf)</h3>"
        "<p><b>Network ▸ Audio levels…</b> montre à quel niveau l'audio de chaque station arrive à ce "
        "récepteur, mesuré par Direwolf (environ 50 est idéal; comparez une station aux autres). La liste "
        "des stations l'affiche aussi (🔊48). Double-cliquez une station pour lui dire comment elle arrive "
        "ici — une ligne est préparée dans sa conversation, vous appuyez sur Send. En FM, le wattmètre ne "
        "dit rien de l'audio : c'est ainsi qu'on règle la sortie de la carte de son. Les radios avec un TNC "
        "KISS intégré ne rapportent aucun niveau.</p>"

        "<h3 style='color:%1;'>Carte réseau</h3>"
        "<p>Qui-entend-qui (A→B : A entend B). Déplacez les nœuds, zoom à la molette, "
        "<b>Re-layout</b> pour réétaler. <b>Clic droit sur un nœud</b> pour clavarder ou "
        "écrire ; cliquez une station pour voir le nom et la localité de l'opérateur selon "
        "la base d'indicatifs embarquée. <b>Map</b> affiche un fond de carte hors ligne et "
        "<b>Tiles</b> choisit la région installée — sans Internet.</p>"

        "<h3 style='color:%1;'>Clés</h3>"
        "<p>Les clés sont publiques — elles authentifient un indicatif, elles ne cachent pas "
        "le message. La première clé vue est acceptée automatiquement (TOFU) ; un changement "
        "de clé déclenche une alerte. Utilisez <b>Get keys from net</b> pour les récupérer et "
        "vérifiez une station en lisant son empreinte à voix haute.</p>"

        "</div>").arg(accent);
    showDocWindow("Mesh25 — Documentation", html);
}

void MainWindow::openAbout()
{
    const QString accent  = Mesh25Theme::accent();
    const QString version = qApp->applicationVersion();
    const QString html = QString(
        "<div style='font-size:13px; line-height:1.5;'>"
        "<h2 style='color:%1;'>Mesh25 <span style='font-size:12px; font-weight:normal;'>"
        "v%2</span></h2>"
        "<p>A native C++/Qt ham-radio <b>mesh messaging station</b> for LiaisonOS, built for "
        "EMCOMM: chat, store-and-forward mail, parking, beacons, mesh routing, a Pathfinder "
        "relay finder, and a who-hears-whom network map — all over AX.25/KISS packet radio, "
        "with modern <b>Ed25519</b> message signing.</p>"

        "<h3 style='color:%1;'>Origin &amp; credits</h3>"
        "<p>Mesh25 grew out of <b>QtChattervox</b>, a Qt front-end to "
        "<b>ChatterVox</b> by <b>Brannon Dorsey</b> — an open-source (MIT) signed text-"
        "messaging protocol for amateur packet radio "
        "(<a href='https://github.com/brannondorsey/chattervox'>github.com/brannondorsey/"
        "chattervox</a>). ChatterVox proved the concept, and its clean, well-documented wire "
        "format is what made this work possible.</p>"
        "<p>Mesh25 is a clean-sheet, all-C++ reimplementation (no Node.js). It keeps the "
        "spirit — <i>authenticated text over amateur radio</i> — while using a new packet "
        "format and upgrading the cryptography from ChatterVox's ECDSA P-192 to <b>Ed25519</b>. "
        "The &ldquo;25&rdquo; is a nod to <b>AX.25</b> — the packet-radio protocol it rides "
        "on — and a happy echo of Ed25519. Our deepest thanks to Brannon Dorsey and "
        "the ChatterVox project for the foundation and the inspiration.</p>"

        "<h3 style='color:%1;'>Author</h3>"
        "<p>Sylvain Deguire (<b>VA2OPS</b>), for the LiaisonOS project.<br>"
        "Built with Qt, OpenSSL (Ed25519) and zlib.</p>"

        "<hr>"

        "<h2 style='color:%1;'>À propos</h2>"
        "<p>Mesh25 est une <b>station de messagerie maillée</b> radioamateur native en "
        "C++/Qt pour LiaisonOS, conçue pour les communications d'urgence (EMCOMM) : "
        "clavardage, courriel en stockage-et-retransmission, mise en attente, balises, "
        "routage mesh, recherche de relais (Pathfinder) et une carte réseau qui-entend-qui — "
        "le tout sur radio par paquet AX.25/KISS, avec signature des messages par "
        "<b>Ed25519</b>.</p>"

        "<h3 style='color:%1;'>Origine et crédits</h3>"
        "<p>Mesh25 est né de <b>QtChattervox</b>, une interface Qt pour <b>ChatterVox</b> de "
        "<b>Brannon Dorsey</b> — un protocole libre (MIT) de messagerie texte signée pour la "
        "radio amateur par paquet "
        "(<a href='https://github.com/brannondorsey/chattervox'>github.com/brannondorsey/"
        "chattervox</a>). ChatterVox a fait la preuve du concept, et son format d'ondes "
        "clair et bien documenté a rendu ce travail possible.</p>"
        "<p>Mesh25 est une réécriture complète en C++ (sans Node.js). Il conserve l'esprit — "
        "<i>du texte authentifié sur les ondes amateurs</i> — tout en adoptant un nouveau "
        "format de paquet et en remplaçant la cryptographie ECDSA P-192 de ChatterVox par "
        "<b>Ed25519</b>. Le &laquo;&nbsp;25&nbsp;&raquo; est un clin d'œil à <b>AX.25</b> — le "
        "protocole radio par paquet sur lequel il circule — et un écho d'Ed25519. Un "
        "immense merci à Brannon Dorsey et au projet ChatterVox pour la fondation et "
        "l'inspiration.</p>"

        "<h3 style='color:%1;'>Auteur</h3>"
        "<p>Sylvain Deguire (<b>VA2OPS</b>), pour le projet LiaisonOS.<br>"
        "Réalisé avec Qt, OpenSSL (Ed25519) et zlib.</p>"
        "</div>").arg(accent, version);
    showDocWindow("Mesh25 — About / À propos", html);
}

// ---- Network ▸ Learned routes (route learning, step 1) ----------------------
// What this station has learned from the traffic it heard: the links (one-way
// or both ways) and, from them, the route to each station. Nothing is sent:
// the view only asks the engine for its table, every 5 s while open.
void MainWindow::openRoutes()
{
    if (m_routesDlg) { m_routesDlg->raise(); m_routesDlg->activateWindow(); return; }
    m_routesDlg = new QDialog(this);
    m_routesDlg->setAttribute(Qt::WA_DeleteOnClose);
    m_routesDlg->setWindowTitle("Mesh25 — Learned routes");
    m_routesDlg->resize(640, 520);
    QVBoxLayout *lay = new QVBoxLayout(m_routesDlg);
    lay->addWidget(new QLabel("Learned from the traffic this station heard and from delivery ACKs. "
                              "<b>Confirmed</b> = seen in that direction; <b>assumed</b> = only the "
                              "reverse was seen (links can be one-way).", m_routesDlg));
    lay->itemAt(0)->widget()->setProperty("wordWrap", true);
    QSplitter *sp = new QSplitter(Qt::Vertical, m_routesDlg);
    m_routesTree = new QTreeWidget(sp);
    m_routesTree->setHeaderLabels({ "Station", "Via", "Hops", "Route" });
    m_routesTree->setRootIsDecorated(false);
    m_linksTree = new QTreeWidget(sp);
    m_linksTree->setHeaderLabels({ "From", "To", "Last heard", "Seen", "Both ways", "Health" });
    m_linksTree->setRootIsDecorated(false);
    sp->addWidget(m_routesTree);
    sp->addWidget(m_linksTree);
    lay->addWidget(sp, 1);
    QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Close, m_routesDlg);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::rejected, m_routesDlg, &QDialog::close);
    connect(m_routesDlg, &QObject::destroyed, this, [this]() {
        m_routesDlg = nullptr; m_routesTree = nullptr; m_linksTree = nullptr; });
    auto ask = [this]() { QJsonObject c; c.insert("type", "routes"); engineCommand(c); };
    QTimer *t = new QTimer(m_routesDlg);
    connect(t, &QTimer::timeout, m_routesDlg, ask);
    t->start(5000);
    ask();
    m_routesDlg->show();
}

void MainWindow::fillRoutes(const QVariantMap &d)
{
    if (!m_routesTree || !m_linksTree) return;
    auto age = [](qint64 s) {
        return s < 60 ? QString("%1 s").arg(s) : s < 3600 ? QString("%1 min").arg(s / 60)
                                                           : QString("%1 h %2").arg(s / 3600).arg((s % 3600) / 60, 2, 10, QChar('0'));
    };
    m_routesTree->clear();
    for (const QVariant &v : d.value("routes").toList()) {
        const QVariantMap r = v.toMap();
        const bool ok = r.value("reachable").toBool();
        const QStringList via = r.value("via").toStringList();
        auto *it = new QTreeWidgetItem(m_routesTree, {
            r.value("dest").toString(),
            !ok ? QString("—") : via.isEmpty() ? QString("direct") : via.join(" → "),
            ok ? QString::number(r.value("hops").toInt()) : QString(),
            !ok ? QString("no way known") : r.value("confirmed").toBool() ? QString("confirmed") : QString("assumed") });
        if (ok && !r.value("confirmed").toBool()) it->setForeground(3, QBrush(QColor(Mesh25Theme::accent())));
        if (!ok) it->setForeground(3, QBrush(QColor("#9e9e9e")));
    }
    m_linksTree->clear();
    QVariantList links = d.value("links").toList();
    std::sort(links.begin(), links.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value("ageS").toLongLong() < b.toMap().value("ageS").toLongLong(); });
    for (const QVariant &v : links) {
        const QVariantMap l = v.toMap();
        const int fails = l.value("fails").toInt();
        auto *it = new QTreeWidgetItem(m_linksTree, {
            l.value("from").toString(), l.value("to").toString(),
            age(l.value("ageS").toLongLong()), QString::number(l.value("count").toInt()),
            l.value("twoWay").toBool() ? QString("yes") : QString("one way so far"),
            l.value("down").toBool() ? QString("down — %1 DMs lost").arg(fails)
                                     : fails ? QString("%1 DM lost").arg(fails) : QString("ok") });
        if (fails) it->setForeground(5, QBrush(QColor(l.value("down").toBool() ? "#ff6b6b" : Mesh25Theme::accent())));
    }
    for (int c = 0; c < m_routesTree->columnCount(); ++c) m_routesTree->resizeColumnToContents(c);
    for (int c = 0; c < m_linksTree->columnCount(); ++c) m_linksTree->resizeColumnToContents(c);
}

void MainWindow::openPathfinder()
{
    bool ok = false;
    const QString target = QInputDialog::getText(this, "Pathfinder",
        "Find who can relay to which station? (callsign):",
        QLineEdit::Normal, "", &ok).trimmed().toUpper();
    if (!ok || target.isEmpty())
        return;
    static const QRegularExpression re("^[A-Z0-9]{1,6}(-([0-9]|1[0-5]))?$");
    if (!re.match(target).hasMatch()) {
        appendSystem(activeChannelKey(), QString("Pathfinder: invalid callsign '%1'.").arg(target));
        return;
    }
    m_pathTarget = target;

    // Broadcast the query.
    QJsonObject cmd; cmd.insert("type", "pathfinder"); cmd.insert("target", target);
    engineCommand(cmd);

    // Results dialog (modeless; fills as PFRs arrive).
    QDialog *dlg = new QDialog(this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowTitle(QString("Pathfinder — reach %1").arg(target));
    dlg->resize(420, 320);
    QVBoxLayout *lay = new QVBoxLayout(dlg);
    lay->addWidget(new QLabel(QString("Stations that can hear %1 (pick one to relay through):").arg(target), dlg));
    QListWidget *list = new QListWidget(dlg);
    lay->addWidget(list, 1);
    QPushButton *relayBtn = new QPushButton("Relay a message via selected…", dlg);
    relayBtn->setEnabled(false);
    lay->addWidget(relayBtn);
    QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Close, dlg);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::rejected, dlg, &QDialog::close);
    connect(list, &QListWidget::currentRowChanged, dlg, [relayBtn](int r){ relayBtn->setEnabled(r >= 0); });

    connect(relayBtn, &QPushButton::clicked, dlg, [this, list, target, dlg]() {
        QListWidgetItem *it = list->currentItem();
        if (!it) return;
        const QString via = it->data(Qt::UserRole).toString();
        bool ok2 = false;
        const QString text = QInputDialog::getText(dlg, "Relay message",
            QString("Message to %1 via %2:").arg(target, via),
            QLineEdit::Normal, "", &ok2).trimmed();
        if (!ok2 || text.isEmpty()) return;
        sendDmVia(target, via, text);
    });

    // Clear our pointers when it closes.
    connect(dlg, &QObject::destroyed, this, [this]() {
        m_pathDialog = nullptr; m_pathList = nullptr; m_pathTarget.clear();
    });

    m_pathDialog = dlg;
    m_pathList = list;
    dlg->show();
}

void MainWindow::openTrace(const QString &target)
{
    if (!m_traceDialog) {
        QDialog *dlg = new QDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setWindowTitle("Traceroute — LiaisonOS Mesh25");
        dlg->resize(560, 340);
        QVBoxLayout *lay = new QVBoxLayout(dlg);
        lay->addWidget(new QLabel("The way a message takes to a station, and the way back "
                                  "(they can differ). Answers can take a minute on a busy channel.", dlg));
        QHBoxLayout *row = new QHBoxLayout();
        QComboBox *to = new QComboBox(dlg);
        to->setEditable(true);
        to->addItems(knownStations());
        to->setMinimumWidth(180);
        QPushButton *go = new QPushButton("Trace", dlg);
        go->setDefault(true);
        row->addWidget(new QLabel("Station:", dlg));
        row->addWidget(to, 1);
        row->addWidget(go);
        lay->addLayout(row);
        QListWidget *list = new QListWidget(dlg);
        list->setWordWrap(true);
        lay->addWidget(list, 1);
        QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Close, dlg);
        lay->addWidget(bb);
        connect(bb, &QDialogButtonBox::rejected, dlg, &QDialog::close);
        connect(go, &QPushButton::clicked, dlg, [this, to]() {
            const QString t = to->currentText().trimmed().toUpper();
            static const QRegularExpression re("^[A-Z0-9]{1,6}(-([0-9]|1[0-5]))?$");
            if (!re.match(t).hasMatch() || t == m_me) {
                traceLine(QString("'%1' is not a station to trace.").arg(t), "#ff6b6b");
                return;
            }
            QJsonObject c; c.insert("type", "trace"); c.insert("target", t);
            engineCommand(c);
        });
        connect(dlg, &QObject::destroyed, this, [this]() { m_traceDialog = nullptr; m_traceList = nullptr; });
        m_traceDialog = dlg;
        m_traceList = list;
        if (!target.isEmpty()) to->setCurrentText(target);
        dlg->show();
        if (!target.isEmpty()) go->click();
        return;
    }
    m_traceDialog->show();
    m_traceDialog->raise();
    m_traceDialog->activateWindow();
    if (!target.isEmpty())
        if (QComboBox *to = m_traceDialog->findChild<QComboBox *>()) {
            to->setCurrentText(target);
            if (QPushButton *go = m_traceDialog->findChild<QPushButton *>()) go->click();
        }
}

void MainWindow::openAudioLevels()
{
    if (!m_audioDlg) {
        QDialog *dlg = new QDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setWindowTitle("Audio levels — LiaisonOS Mesh25");
        dlg->resize(640, 360);
        QVBoxLayout *lay = new QVBoxLayout(dlg);
        m_audioNote = new QLabel(dlg);
        m_audioNote->setWordWrap(true);
        lay->addWidget(m_audioNote);
        m_audioTree = new QTreeWidget(dlg);
        m_audioTree->setRootIsDecorated(false);
        m_audioTree->setHeaderLabels({ "Station", "Arrives at", "Last", "Tones", "Frames", "Heard", "" });
        m_audioTree->setContextMenuPolicy(Qt::CustomContextMenu);
        lay->addWidget(m_audioTree, 1);
        // Tell a station how it arrives here: opens a talk with the line ready (not sent).
        auto tell = [this](const QString &call) {
            if (!m_audio || call.isEmpty()) return;
            const auto st = m_audio->stations().value(call);
            const auto v = m_audio->verdict(call);
            const int med = m_audio->median();
            QString text = QString("Your audio arrives here at %1").arg(st.average());
            const int ref = med > 0 ? med : 50;
            if (v == AudioLevels::Verdict::Low)
                text += st.average() * 3 < ref ? " — far too low, raise your output a lot"
                                               : " — a bit low, raise your output a little";
            if (v == AudioLevels::Verdict::High)
                text += st.average() > ref * 2 ? " — far too high, lower your output a lot"
                                               : " — a bit high, lower your output a little";
            if (v == AudioLevels::Verdict::Ok)   text += " — good";
            if (med > 0) text += QString(" (others here: about %1)").arg(med);
            openDmTo(call);
            m_input->setText(text + ".");
            m_input->setFocus();
        };
        connect(m_audioTree, &QTreeWidget::itemDoubleClicked, dlg, [tell](QTreeWidgetItem *it) {
            if (it) tell(it->data(0, Qt::UserRole).toString()); });
        connect(m_audioTree, &QTreeWidget::customContextMenuRequested, dlg, [this, tell](const QPoint &p) {
            QTreeWidgetItem *it = m_audioTree->itemAt(p);
            if (!it) return;
            const QString call = it->data(0, Qt::UserRole).toString();
            QMenu m;
            m.addAction(QString("✉  Tell %1 how it arrives here…").arg(call), [tell, call]() { tell(call); });
            m.exec(m_audioTree->viewport()->mapToGlobal(p));
        });
        QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Close, dlg);
        lay->addWidget(bb);
        connect(bb, &QDialogButtonBox::rejected, dlg, &QDialog::close);
        QTimer *t = new QTimer(dlg);                    // "Heard" ages while open
        connect(t, &QTimer::timeout, this, [this]() { fillAudioLevels(); });
        t->start(5000);
        connect(dlg, &QObject::destroyed, this, [this]() { m_audioDlg = nullptr; m_audioTree = nullptr; m_audioNote = nullptr; });
        m_audioDlg = dlg;
    }
    fillAudioLevels();
    m_audioDlg->show();
    m_audioDlg->raise();
    m_audioDlg->activateWindow();
}

void MainWindow::fillAudioLevels()
{
    if (!m_audioTree) return;
    if (!m_audio) {
        m_audioNote->setText("<b>Only with the Direwolf (soundcard) modes.</b> This station uses a radio's "
                             "built-in KISS TNC, which does not report audio levels.");
        m_audioTree->clear();
        return;
    }
    const int med = m_audio->median();
    m_audioNote->setText(QString("How loud each station's audio arrives at <b>this</b> receiver, from Direwolf "
                                 "(about 50 is ideal; compare a station with the others). "
                                 "Double-click a station to tell it how it arrives here.%1")
                             .arg(!m_audio->active() ? "<br><b>No Direwolf output found yet.</b>"
                                  : med > 0 ? QString("<br>Stations here arrive at about <b>%1</b>.").arg(med)
                                            : QString("<br>Nothing decoded yet.")));
    const QString keep = m_audioTree->currentItem() ? m_audioTree->currentItem()->data(0, Qt::UserRole).toString() : QString();
    m_audioTree->clear();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QList<QString> calls = m_audio->stations().keys();
    std::sort(calls.begin(), calls.end());
    for (const QString &c : calls) {
        const auto st = m_audio->stations().value(c);
        if (st.last.isEmpty()) continue;
        const auto &l = st.last.last();
        const qint64 ago = (now - l.ts) / 1000;
        const auto v = m_audio->verdict(c);
        auto *it = new QTreeWidgetItem(m_audioTree, {
            c, QString::number(st.average()), QString::number(l.level),
            QString("%1/%2").arg(l.mark).arg(l.space), QString::number(st.frames),
            l.ts == 0 ? QString("earlier") : ago < 60 ? QString("%1 s").arg(ago) : QString("%1 min").arg(ago / 60),
            AudioLevels::verdictText(v) });
        it->setData(0, Qt::UserRole, c);
        const QString col = v == AudioLevels::Verdict::Low ? Mesh25Theme::accent() : v == AudioLevels::Verdict::High ? "#ff6b6b"
                          : v == AudioLevels::Verdict::Ok ? Mesh25Theme::accent() : "#9e9e9e";
        it->setForeground(6, QBrush(QColor(col)));
        it->setForeground(1, QBrush(QColor(col)));
        if (c == keep) m_audioTree->setCurrentItem(it);
    }
    for (int i = 0; i < m_audioTree->columnCount(); ++i) m_audioTree->resizeColumnToContents(i);
}

RawViewWindow *MainWindow::rawViewWindow()
{
    if (!m_rawView) {
        // Parentless -> its own window, not pinned on top of the main window.
        m_rawView = new RawViewWindow(nullptr);
        WindowMemory::attach(m_rawView, "rawview");
    }
    return m_rawView;
}

RangeTestWindow *MainWindow::rangeWindow()
{
    if (!m_range) {
        // Parentless -> its own window, not pinned on top of the main window.
        m_range = new RangeTestWindow(m_me,
            [this](const QJsonObject &c) { engineCommand(c); },
            [this]() {
                return gpsFixFresh() ? QString("%1,%2").arg(m_gpsLat, 0, 'f', 5).arg(m_gpsLon, 0, 'f', 5)
                                     : myGrid();
            }, nullptr);
        WindowMemory::attach(m_range, "rangetest");
    }
    return m_range;
}

void MainWindow::showKissBar(bool down, const QString &detail)
{
    if (!m_kissBar) return;
    static const QString red = "QFrame { background:#5c1a1a; border:1px solid #cc4444; border-radius:4px; }"
                               "QLabel { color:#ffd6d6; border:none; }";
    static const QString green = "QFrame { background:#173d22; border:1px solid " + Mesh25Theme::accent() + "; border-radius:4px; }"
                                 "QLabel { color:#d6ffe0; border:none; }";
    if (!m_kissHide) {
        m_kissHide = new QTimer(this);
        m_kissHide->setSingleShot(true);
        connect(m_kissHide, &QTimer::timeout, this, [this]() {
            if (m_tnc && m_tnc->isConnected()) m_kissBar->hide();
        });
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    while (!m_kissDrops.isEmpty() && now - m_kissDrops.first() > 5 * 60 * 1000) m_kissDrops.removeFirst();
    const QString drops = m_kissDrops.size() >= 2
        ? QString("<br><b>The link dropped %1 times in the last 5 min</b> — check the TNC, its cable "
                  "or Direwolf.").arg(m_kissDrops.size())
        : QString();
    static const QString amber = "QFrame { background:#4a3505; border:1px solid " + Mesh25Theme::accent() + "; border-radius:4px; }"
                                 "QLabel { color:#ffe8c0; border:none; }";
    if (!down) {
        if (!m_kissBar->isVisible()) return;           // it was never down: nothing to say
        // The port is open again - that does not prove the radio is on (a
        // cable adapter, Bluetooth or Direwolf open with the HT off). Stay
        // until a frame is heard from the radio.
        m_kissWaitRadio = true;
        m_kissHide->stop();
        m_kissBar->setStyleSheet(amber);
        m_kissLbl->setText(QString("<b>KISS port open again</b> (%1), but <b>nothing heard from the radio yet</b> "
                                   "— is the radio on? This goes away when a station is heard.%2")
                               .arg(m_kissDevice.toHtmlEscaped(), drops));
        return;
    }
    m_kissWaitRadio = false;
    m_kissHide->stop();
    m_kissBar->setStyleSheet(red);
    m_kissLbl->setText(QString("<b>⚠ KISS TNC not connected</b> (%1) — nothing goes on the air. "
                               "Mesh25 retries every 5 s; <b>Reconnect</b> forces it now.%2%3")
                           .arg(m_kissDevice.toHtmlEscaped(),
                                detail.isEmpty() ? QString() : "<br><small>" + detail.toHtmlEscaped() + "</small>",
                                drops));
    m_kissBar->show();
}

void MainWindow::kissRadioHeard()
{
    if (!m_kissWaitRadio || !m_kissBar || !m_kissBar->isVisible()) return;
    m_kissWaitRadio = false;
    m_kissBar->setStyleSheet("QFrame { background:#173d22; border:1px solid " + Mesh25Theme::accent() + "; border-radius:4px; }"
                             "QLabel { color:#d6ffe0; border:none; }");
    m_kissLbl->setText(QString("<b>✓ Radio heard</b> on the KISS TNC (%1) — back on the air.")
                           .arg(m_kissDevice.toHtmlEscaped()));
    if (m_kissHide) m_kissHide->start(10000);
}

void MainWindow::traceLine(const QString &text, const QString &color)
{
    const QString line = QDateTime::currentDateTime().toString("HH:mm:ss") + "  " + text;
    if (m_traceList) {
        QListWidgetItem *it = new QListWidgetItem(line, m_traceList);
        it->setForeground(QColor(color));
        m_traceList->scrollToBottom();
    } else {
        appendSystem(activeChannelKey(), "Traceroute: " + text);
    }
}

MailWindow *MainWindow::mailbox()
{
    if (!m_mail) {
        // Parentless → independent window, not pinned on top of the main window.
        m_mail = new MailWindow(m_me, nullptr);
        WindowMemory::attach(m_mail, "mail");
        m_mail->setAttribute(Qt::WA_QuitOnClose, false);
        connect(m_mail, &MailWindow::changed, this, &MainWindow::remoteMailSyncSoon);
        connect(m_mail, &MailWindow::sendRequested, this,
                [this](const QString &to, const QString &id,
                       const QString &subject, const QString &body,
                       bool viaMesh, const QString &relayVia, const QString &parkHost) {
            QJsonObject cmd;
            if (!parkHost.isEmpty()) {
                // Store-and-forward: leave it at a mailbox host for later pickup.
                cmd.insert("type", "park");
                cmd.insert("host", parkHost);
                cmd.insert("to", to);
                cmd.insert("id", id);
                cmd.insert("subject", subject);
                cmd.insert("body", body);
            } else {
                cmd.insert("type", "mail");
                cmd.insert("to", to);
                cmd.insert("id", id);
                cmd.insert("subject", subject);
                cmd.insert("body", body);
                cmd.insert("mesh", viaMesh);
                if (viaMesh && !relayVia.isEmpty())
                    cmd.insert("via", relayVia);   // pinned relay station
            }
            engineCommand(cmd);
        });
        // Dropping a held (Park) message -> tell the engine to purge it.
        connect(m_mail, &MailWindow::purgeRequested, this, [this](const QString &id) {
            QJsonObject cmd; cmd.insert("type", "park-remove"); cmd.insert("id", id);
            engineCommand(cmd);
        });
        // "Send now" -> force-deliver a held message to its recipient.
        connect(m_mail, &MailWindow::sendHeldRequested, this, [this](const QString &id) {
            QJsonObject cmd; cmd.insert("type", "park-send"); cmd.insert("id", id);
            engineCommand(cmd);
            setStatus("📤 Sending the held message now…", "#6cb6ff");
        });
        // "Check parked" -> broadcast "any station holding my mail, send it".
        connect(m_mail, &MailWindow::checkParkedRequested, this, [this] {
            QJsonObject cmd; cmd.insert("type", "park-request");
            engineCommand(cmd);
            setStatus("📨 Asking for any parked mail…", "#6cb6ff");
        });
        m_mail->setStyleSheet(companionStyle());   // match the current Dark/Light theme
    }
    m_mail->setMyCall(m_me);
    // Offer the currently-heard stations as pinnable relays (most-recent first,
    // excluding ourselves) so the operator can force a trusted relay path.
    QList<QPair<QDateTime, QString>> heard;
    for (auto it = m_stations.constBegin(); it != m_stations.constEnd(); ++it)
        if (it.key() != m_me) heard.append({ it.value().lastHeard, it.key() });
    std::sort(heard.begin(), heard.end(),
              [](const auto &a, const auto &b) { return a.first > b.first; });
    QStringList relays;
    for (const auto &h : heard) relays << h.second;
    m_mail->setRelayStations(relays);
    return m_mail;
}

void MainWindow::openMailbox()
{
    MailWindow *m = mailbox();
    m->show(); m->raise(); m->activateWindow();
}

void MainWindow::composeMail()
{
    // Prefill To only if the active tab is a station (a DM), not CQ/a room.
    const QString key = activeChannelKey();
    static const QRegularExpression re("^[A-Z0-9]{1,6}(-([0-9]|1[0-5]))?$");
    const bool isStation = !m_defaultCodes.contains(key) && re.match(key).hasMatch();
    mailbox()->openCompose(isStation ? key : QString());
}

MainWindow::Theme MainWindow::currentTheme() const
{
    Theme t;
    if (m_themeName == "Light") {
        t.winBg="#f2f2f2"; t.panelBg="#ffffff"; t.text="#141414"; t.meta="#777";
        t.sys="#999"; t.nameMine=Mesh25Theme::accent(); t.nameOther="#1e5fb0"; t.border="#cccccc";
        t.inputBg="#ffffff"; t.tabBg="#e4e4e4"; t.tabText="#333"; t.tabSelBg="#ffffff";
        t.btnBg=Mesh25Theme::mid(); t.btnHover=Mesh25Theme::accent();
    } else { // Dark
        t.winBg="#111"; t.panelBg="#0b0b0b"; t.text="#eee"; t.meta="#888";
        t.sys="#777"; t.nameMine=Mesh25Theme::accent(); t.nameOther="#6cb6ff"; t.border="#222";
        t.inputBg="#1a1a1a"; t.tabBg="#1a1a1a"; t.tabText="#bbb"; t.tabSelBg="#0b0b0b";
        t.btnBg=Mesh25Theme::mid(); t.btnHover=Mesh25Theme::accent();
    }
    if (m_customText.isValid()) t.text    = m_customText.name();
    if (m_customBg.isValid())  { t.panelBg = m_customBg.name(); t.winBg = m_customBg.name(); }
    return t;
}

int MainWindow::uiSize()   const { return qMax(11, m_fontSize - 1); }
int MainWindow::metaSize() const { return qMax(9,  m_fontSize - 4); }
int MainWindow::sysSize()  const { return qMax(10, m_fontSize - 3); }

void MainWindow::applyTheme()
{
    const Theme t = currentTheme();
    // NOTE: no `color` on QTabBar::tab — tab text colour is set per-tab in
    // applyTabColors() (a stylesheet tab colour would override setTabTextColor,
    // which is how per-room accents like the red Emergency tab are drawn).
    setStyleSheet(QString(
        "QMainWindow, QMenuBar, QMenu { background: %1; color: %3; }"
        "QMenuBar::item:selected, QMenu::item:selected { background: %9; }"
        "QWidget { background: %1; color: %3; font-size: %7px; }"
        "QTabWidget::pane { border: 1px solid %5; }"
        "QTabBar::tab { background: %6; padding: 6px 14px; border: 1px solid %5; font-size: %7px; }"
        "QTabBar::tab:selected { background: %2; }"
        "QTextEdit { background: %2; border: none; color: %3; font-size: %8px; }"
        "QListWidget { background: %2; border: 1px solid %5; color: %3; font-size: %7px; }"
        "QListWidget::item:selected { background: %9; color: #fff; }"
        "QLineEdit { background: %4; border: 1px solid %5; padding: 6px; color: %3; font-size: %8px; }"
        "QPushButton { background: %9; border: none; padding: 6px 12px; color: #fff; font-size: %7px; }"
        "QPushButton:hover { background: %10; }"
        "QPushButton:disabled { background: #555; color: #999; }")
        .arg(t.winBg, t.panelBg, t.text, t.inputBg, t.border, t.tabBg)
        .arg(uiSize()).arg(m_fontSize).arg(t.btnBg).arg(t.btnHover));

    for (auto it = m_logs.constBegin(); it != m_logs.constEnd(); ++it)
        renderChannel(it.key());
    applyTabColors();
    setStatus(m_status ? m_status->text() : QString(), m_lastStatusColor);
    applyThemeToCompanions();   // the Mail window follows Dark/Light too
}

// A stylesheet matching the current theme for the companion Mail window (a
// separate top-level widget that doesn't inherit the main window's style).
QString MainWindow::companionStyle() const
{
    const Theme t = currentTheme();
    // Buttons are ALWAYS green (hardcoded, not a theme token) so they're clearly
    // visible on both Light and Dark — the white-on-white trap otherwise.
    return QString(
        "QWidget { background: %1; color: %3; font-size: %7px; }"
        "QDialog { background: %1; color: %3; }"
        "QLabel { background: transparent; }"
        "QTextEdit, QPlainTextEdit { background: %2; border: 1px solid %5; color: %3; font-size: %8px; }"
        "QListWidget { background: %2; border: 1px solid %5; color: %3; font-size: %7px; }"
        "QListWidget::item:selected { background: " + Mesh25Theme::mid() + "; color: #fff; }"
        "QTableWidget { background: %2; border: 1px solid %5; color: %3; gridline-color: %5; }"
        "QTableWidget::item:selected { background: " + Mesh25Theme::mid() + "; color: #fff; }"
        "QHeaderView::section { background: %6; color: %3; border: 1px solid %5; padding: 4px; }"
        // Inputs get a FIXED #888 border (never the theme border token): the Dark
        // border is #222 on #1a1a1a — invisible. Same trap as the checkbox below.
        "QLineEdit, QComboBox, QSpinBox { background: %4; border: 1px solid #888; padding: 6px; color: %3; font-size: %8px; }"
        "QLineEdit:focus, QComboBox:focus, QSpinBox:focus { border: 1px solid " + Mesh25Theme::accent() + "; }"
        "QCheckBox { background: transparent; spacing: 8px; }"
        "QCheckBox::indicator { width: 18px; height: 18px; border: 2px solid #888; border-radius: 3px; background: %4; }"
        "QCheckBox::indicator:checked { background: " + Mesh25Theme::mid() + "; border: 2px solid " + Mesh25Theme::accent() + "; }"
        "QComboBox QAbstractItemView { background: %2; color: %3; selection-background-color: " + Mesh25Theme::mid() + "; }"
        "QPushButton { background: " + Mesh25Theme::mid() + "; border: none; padding: 6px 12px; color: #fff; font-weight: bold; font-size: %7px; }"
        "QPushButton:hover, QPushButton:checked { background: " + Mesh25Theme::accent() + "; }"
        "QPushButton:disabled { background: #555; color: #999; }")
        .arg(t.winBg, t.panelBg, t.text, t.inputBg, t.border, t.tabBg)
        .arg(uiSize()).arg(m_fontSize);
}

void MainWindow::applyThemeToCompanions()
{
    const bool dark = (m_themeName != "Light");
    if (m_mail)    m_mail->setStyleSheet(companionStyle());
    if (m_keysWin) m_keysWin->setStyleSheet(companionStyle());
    if (m_netmap)  m_netmap->applyTheme(dark);   // the graph owns its own themed styling
    if (m_mapWin)  m_mapWin->applyTheme(dark);
}

void MainWindow::applyTabColors()
{
    const QColor normal(currentTheme().tabText);
    for (int i = 0; i < m_tabs->count(); ++i) {
        QWidget *w = m_tabs->widget(i);
        const QString key = w ? w->property("channel").toString() : QString();
        const QColor accent = m_roomColors.value(key, QColor());
        m_tabs->tabBar()->setTabTextColor(i, accent.isValid() ? accent : normal);
    }
}

QString MainWindow::msgHtml(const Msg &m, const Theme &t) const
{
    if (m.system) {
        return QString("<div style='color:%1; font-size:%2px; margin:2px 0;'>%3</div>")
            .arg(t.sys).arg(sysSize()).arg(m.text.toHtmlEscaped());
    }
    if (m.state == MsgMissing || m.state == MsgLost || m.state == MsgUnsent) {
        return QString("<div style='color:%1; font-size:%2px; font-style:italic; margin:2px 0;'>%3</div>")
            .arg(t.sys).arg(sysSize()).arg(m.text.toHtmlEscaped());
    }
    const QString nameColor = m.mine ? t.nameMine : t.nameOther;
    const bool late = (m.state == MsgLate);
    const QString lateTag = late
        ? QString("<span style='color:" + Mesh25Theme::accent() + "; font-size:%1px;'> &nbsp;late</span>").arg(metaSize())
        : QString();
    return QString(
        "<div style='margin:5px 0;'>"
        "<span style='color:%1; font-weight:bold; font-size:%2px;'>%3</span>"
        "<span style='color:%4; font-size:%5px;'> &nbsp;%6</span>%9<br>"
        "<span style='color:%7; font-size:%2px;%10'>%8</span></div>")
        .arg(nameColor).arg(m_fontSize).arg(m.who.toHtmlEscaped())
        .arg(t.meta).arg(metaSize()).arg(m.meta.toHtmlEscaped())
        .arg(m.state == MsgWaiting ? t.meta : t.text, m.text.toHtmlEscaped(), lateTag,
             late ? QStringLiteral(" font-style:italic;") : QString());
}

void MainWindow::renderChannel(const QString &key)
{
    QTextEdit *log = m_logs.value(key, nullptr);
    if (!log) return;
    const Theme t = currentTheme();
    log->clear();
    const QList<Msg> &hist = m_history[key];
    for (const Msg &m : hist)
        log->append(msgHtml(m, t));
    log->verticalScrollBar()->setValue(log->verticalScrollBar()->maximum());
}

void MainWindow::setThemeDark()  { m_themeName = "Dark";  saveSettings(); applyTheme(); }
void MainWindow::setThemeLight() { m_themeName = "Light"; saveSettings(); applyTheme(); }
void MainWindow::increaseFont()  { m_fontSize = qMin(28, m_fontSize + 1); saveSettings(); applyTheme(); }
void MainWindow::decreaseFont()  { m_fontSize = qMax(10, m_fontSize - 1); saveSettings(); applyTheme(); }

void MainWindow::chooseTextColor()
{
    const QColor c = QColorDialog::getColor(currentTheme().text.isEmpty()
                        ? QColor("#eee") : QColor(currentTheme().text), this, "Text colour");
    if (c.isValid()) { m_customText = c; saveSettings(); applyTheme(); }
}

void MainWindow::chooseBgColor()
{
    const QColor c = QColorDialog::getColor(QColor(currentTheme().panelBg), this, "Background colour");
    if (c.isValid()) { m_customBg = c; saveSettings(); applyTheme(); }
}

void MainWindow::resetColors()
{
    m_customText = QColor();
    m_customBg = QColor();
    saveSettings();
    applyTheme();
}

void MainWindow::setRoomColor()
{
    const QString key = activeChannelKey();
    if (key.isEmpty()) return;
    const QColor init = m_roomColors.value(key, QColor(currentTheme().tabText));
    const QColor c = QColorDialog::getColor(init, this,
        QString("Tab colour for %1").arg(m_display.value(key, key)));
    if (c.isValid()) {
        m_roomColors.insert(key, c);
        saveSettings();
        applyTabColors();
    }
}

void MainWindow::clearRoomColor()
{
    const QString key = activeChannelKey();
    if (m_roomColors.remove(key) > 0) {
        saveSettings();
        applyTabColors();
    }
}

void MainWindow::loadSettings()
{
    // ALL settings live in the one default file (LiaisonOS/Mesh25.conf) — the
    // same file as the station SSID and map options, the one that survives a
    // LiaisonOS Live reboot. Theme/colors/beacons used to sit in the legacy
    // QtChattervox.conf (carried over from the old GUI) and were lost on every
    // Live boot. One-time migration: pull the legacy values in, then never
    // read the old file again (it is left in place).
    QSettings s;
    if (!s.contains("theme")) {
        QSettings old("LiaisonOS", "QtChattervox");
        const QStringList legacy = old.allKeys();
        for (const QString &k : legacy) s.setValue(k, old.value(k));
        if (!legacy.isEmpty()) s.sync();
    }
    m_themeName = s.value("theme", "Dark").toString();
    m_fontSize  = s.value("fontSize", 15).toInt();
    const QString tc = s.value("customText").toString();
    const QString bc = s.value("customBg").toString();
    if (!tc.isEmpty()) m_customText = QColor(tc);
    if (!bc.isEmpty()) m_customBg = QColor(bc);

    m_beaconEnabled  = s.value("beaconEnabled", false).toBool();
    m_beaconInterval = s.value("beaconInterval", 15).toInt();
    m_beaconText     = s.value("beaconText", "QRV").toString();
    m_beaconAtStart  = s.value("beaconAtStart", false).toBool();
    m_beaconSmart    = s.value("beaconSmart", false).toBool();
    m_beaconMoveM    = s.value("beaconMoveM", 100).toInt();
    m_beaconMinS     = s.value("beaconMinS", 30).toInt();
    m_parkHostEnabled = s.value("parkHostEnabled", false).toBool();

    s.beginGroup("roomColors");
    const QStringList keys = s.childKeys();
    for (const QString &k : keys) {
        const QColor c(s.value(k).toString());
        if (c.isValid()) m_roomColors.insert(k, c);
    }
    s.endGroup();
    // Default accent: Emergency tab is red unless the operator overrode it.
    if (!keys.contains("EMERG") && !m_roomColors.contains("EMERG"))
        m_roomColors.insert("EMERG", QColor("#e23b3b"));
}

void MainWindow::saveSettings()
{
    QSettings s;   // the default LiaisonOS/Mesh25.conf — see loadSettings()
    s.setValue("theme", m_themeName);
    s.setValue("fontSize", m_fontSize);
    s.setValue("customText", m_customText.isValid() ? m_customText.name() : "");
    s.setValue("customBg",  m_customBg.isValid()  ? m_customBg.name()  : "");

    s.beginGroup("roomColors");
    s.remove("");   // clear the group, then rewrite current accents
    for (auto it = m_roomColors.constBegin(); it != m_roomColors.constEnd(); ++it)
        if (it.value().isValid())
            s.setValue(it.key(), it.value().name());
    s.endGroup();

    s.setValue("beaconEnabled", m_beaconEnabled);
    s.setValue("beaconInterval", m_beaconInterval);
    s.setValue("beaconText", m_beaconText);
    s.setValue("beaconAtStart", m_beaconAtStart);
    s.setValue("beaconSmart", m_beaconSmart);
    s.setValue("beaconMoveM", m_beaconMoveM);
    s.setValue("beaconMinS", m_beaconMinS);
    s.setValue("parkHostEnabled", m_parkHostEnabled);
}

// ---- chat transcript persistence ------------------------------------------

QString MainWindow::historyPath() const
{
    return mesh25::chatDir() + "/history.json";
}

void MainWindow::scheduleHistorySave()
{
    if (m_historySaveTimer) m_historySaveTimer->start();   // (re)arm the debounce
}

void MainWindow::saveHistory()
{
    QJsonObject channels;
    for (auto it = m_history.constBegin(); it != m_history.constEnd(); ++it) {
        const QList<Msg> &hist = it.value();
        if (hist.isEmpty()) continue;
        QJsonArray arr;
        const int start = qMax(0, hist.size() - 300);   // keep the last 300 per room
        for (int i = start; i < hist.size(); ++i) {
            const Msg &m = hist[i];
            QJsonObject mo;
            mo.insert("who", m.who);
            mo.insert("text", m.text);
            mo.insert("meta", m.meta);
            mo.insert("mine", m.mine);
            mo.insert("system", m.system);
            if (m.at > 0) mo.insert("at", (double) m.at);
            if (m.seq > 0 || m.state != MsgNormal) {
                mo.insert("origin", m.origin);
                mo.insert("day", m.day);
                mo.insert("seq", m.seq);
                mo.insert("state", m.state);
            }
            arr.append(mo);
        }
        QJsonObject ch;
        ch.insert("display", m_display.value(it.key(), it.key()));
        ch.insert("msgs", arr);
        channels.insert(it.key(), ch);
    }
    QJsonObject root;
    root.insert("channels", channels);
    QDir().mkpath(QFileInfo(historyPath()).absolutePath());
    QFile f(historyPath());
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
        f.close();
    }
}

void MainWindow::loadHistory()
{
    QFile f(historyPath());
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    const QJsonObject channels = root.value("channels").toObject();
    for (auto it = channels.constBegin(); it != channels.constEnd(); ++it) {
        const QString key = it.key();
        const QJsonObject ch = it.value().toObject();
        const QString display = ch.value("display").toString(key);
        // Default rooms already have tabs; recreate DM / custom-room tabs.
        ensureTab(key, display, /*closable=*/ !m_defaultCodes.contains(key));
        QList<Msg> hist;
        const QJsonArray arr = ch.value("msgs").toArray();
        for (const QJsonValue &v : arr) {
            const QJsonObject mo = v.toObject();
            Msg m;
            m.who    = mo.value("who").toString();
            m.text   = mo.value("text").toString();
            m.meta   = mo.value("meta").toString();
            m.mine   = mo.value("mine").toBool();
            m.system = mo.value("system").toBool();
            m.origin = mo.value("origin").toString();
            m.day    = mo.value("day").toString();
            m.seq    = mo.value("seq").toInt();
            m.state  = mo.value("state").toInt();
            m.at     = (qint64) mo.value("at").toDouble();
            // A hole still "requesting" when we closed can't be answered now.
            if (m.state == MsgMissing) {
                m.state = MsgLost;
                m.text  = QString("✗ message #%1 from %2 not received").arg(m.seq).arg(m.origin);
            }
            if (m.state == MsgWaiting) {     // closed while it was held: it never went out
                m.state = MsgUnsent;
                m.text  = QString("✗ not sent (Mesh25 closed while it was waiting): %1").arg(m.text);
            }
            hist.append(m);
        }
        m_history[key] = hist;
        renderChannel(key);
    }
}

void MainWindow::clearCurrentRoom()
{
    const QString key = activeChannelKey();
    QTextEdit *log = m_logs.value(key, nullptr);
    if (!log) return;
    const QString name = m_display.value(key, key);
    if (QMessageBox::question(this, "Clear messages",
            QString("Clear the messages shown in \"%1\"?\n\n"
                    "This only clears your local view — nothing is sent on air.").arg(name),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    m_history[key].clear();
    log->clear();
    saveHistory();   // persist the cleared state immediately
}

// ---- bridge I/O -----------------------------------------------------------

void MainWindow::closeEvent(QCloseEvent *event)
{
    // A normal close signs off on the air first (QRT, sent twice), so the
    // other stations see us leave. Once it has gone out, finishSignOff()
    // closes again and we fall through.
    if (!m_signedOff && m_engine && m_tnc && m_tnc->isConnected()) {
        m_signedOff = true;
        event->ignore();
        if (m_input) m_input->setEnabled(false);
        setStatus("73 — signing off (QRT)…", Mesh25Theme::accent());
        sendCmd(QJsonObject{ {"type", "qrt"} });
        QTimer::singleShot(6000, this, [this]{ close(); });   // never hang on a dead link
        return;
    }
    // Closing the window stops the mode. The engine runs in-process (no child
    // to reap), so the old QProcess-bridge crash-on-shutdown class of bug is gone.
    saveHistory();   // persist transcripts so rooms come back on next launch
    // Close companion windows (the net map is parentless) so they don't linger.
    if (m_netmap)  m_netmap->close();
    if (m_mapWin)  m_mapWin->close();
    if (m_mail)    m_mail->close();
    if (m_range)   m_range->close();
    if (m_keysWin) m_keysWin->close();
    if (m_tnc) m_tnc->close();       // release the TNC socket/serial cleanly
    QMainWindow::closeEvent(event);
}

// Resolve the operator callsign + KISS device, then build the in-process stack:
// Keystore (identity) -> KissTnc (TCP/serial) -> MeshEngine (the brain).
void MainWindow::initBackend()
{
    // Callsign from the operator profile (user.json). SSID optional.
    QString call;
    {
        QFile f(QDir::homePath() + "/.config/liaisonos/user.json");
        if (f.open(QIODevice::ReadOnly)) {
            const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
            call = o.value("callsign").toString().trimmed();
        }
    }
    if (call.isEmpty()) call = qEnvironmentVariable("MESH25_CALL", "N0CALL");
    const int dash = call.indexOf('-');
    m_ssid = dash >= 0 ? call.mid(dash + 1).toInt() : 0;
    const QString base = dash >= 0 ? call.left(dash) : call;

    // SSID override, Mesh25 only. user.json holds the plain callsign because
    // every other app reads it (Winlink, the logger, APRS), but one operator
    // legitimately runs several stations at once — a base on air 24/7 and a
    // mobile that appears on the road. --ssid / MESH25_SSID gives this station
    // its own routing address without touching the shared callsign.
    // Precedence: the SSID set in Mesh25 (Station ▸ SSID…) wins, then the
    // MESH25_SSID env override for automation, then a dash in the callsign.
    {
        QSettings st;
        if (st.contains("station/ssid")) {
            const int v = st.value("station/ssid").toInt();
            if (v >= 0 && v <= 15) m_ssid = v;
        } else {
            const QString ssidEnv = qEnvironmentVariable("MESH25_SSID");
            bool ok = false;
            const int v = ssidEnv.toInt(&ok);
            if (!ssidEnv.isEmpty() && ok && v >= 0 && v <= 15) m_ssid = v;
        }
    }
    m_baseCall = base;

    // KISS device: a chain-arg (set by the mode def) wins; else env; else the
    // Direwolf TCP default.
    if (m_kissDevice.isEmpty()) {
        m_kissDevice = qEnvironmentVariable("MESH25_KISS", "kiss://localhost:8001");
        m_baud = qEnvironmentVariable("MESH25_BAUD", "9600").toInt();
    }

    // Keystore — generate our identity on first run so we sign by default.
    const QString ksPath = QDir::homePath() + "/.config/liaisonos/mesh25/keystore.txt";
    QDir().mkpath(QFileInfo(ksPath).absolutePath());
    m_ks = new mesh25::Keystore(ksPath.toStdString());
    if (!m_ks->hasPrivateKey(base.toStdString()))
        m_ks->generateIdentity(base.toStdString());

    m_tnc = new KissTnc(this);
    m_engine = new MeshEngine(m_tnc, m_ks, this);
    m_engine->setIdentity(base, m_ssid);
    connect(m_engine, &MeshEngine::engineEvent, this, &MainWindow::onEngineEvent);
    if (m_cot) m_cot->setEngine(m_engine);   // ATAK chat goes on RF through the engine

    appendSystem("CQ", QString("Opening TNC: %1").arg(m_kissDevice));
    connect(m_tnc, &KissTnc::frameReceived, this, [this]() { kissRadioHeard(); });
    connect(m_tnc, &KissTnc::rawFrame, this, [this](bool tx, const QByteArray &ax25, bool ok) {
        if (m_rawView) m_rawView->addFrame(tx, ax25, ok);
    });
    connect(m_tnc, &KissTnc::kissState, this, [this](bool ok, const QString &msg) {
        if (ok) { if (m_kissBar && m_kissBar->isVisible()) showKissBar(false); return; }
        // The port is open but the TNC is at its command prompt: red, loud.
        showKissBar(true, msg);
        m_kissLbl->setText(QString("<b>⚠ The TNC is NOT in KISS mode</b> (%1) — nothing is sent or received."
                                   "<br>%2").arg(m_kissDevice.toHtmlEscaped(), msg.toHtmlEscaped()));
        appendSystem(activeChannelKey(), "KISS TNC: " + msg);
    });
    connect(m_tnc, &KissTnc::statusChanged, this, [this](const QString &msg) {
        if (m_kissBar && m_kissBar->isVisible() && m_tnc && !m_tnc->isConnected()) showKissBar(true, msg);
    });
    m_engine->start();                 // emits 'ready'
    m_tnc->open(m_kissDevice, m_baud); // connects + emits status open/close
    // Direwolf (soundcard) modes: read how loud each station arrives here.
    if (m_kissDevice.startsWith("kiss://", Qt::CaseInsensitive)) {
        m_audio = new AudioLevels(this);
        connect(m_audio, &AudioLevels::levelHeard, this, [this]() {
            if (m_audioDlg) fillAudioLevels();
            refreshRoster();
        });
        m_audio->start();
        refreshRoster();                // what Direwolf decoded before we started shows at once
    }
    // Not up a few seconds after start: say so (a link that comes up hides it).
    QTimer::singleShot(4000, this, [this]() {
        if (m_tnc && !m_tnc->isConnected()) showKissBar(true, m_tnc->status());
    });
}

void MainWindow::engineCommand(const QJsonObject &cmd)
{
    if (m_engine) m_engine->command(cmd.toVariantMap());
}

// Engine -> GUI. Convert to a QJsonObject so the existing handlers (which read
// o.value(...).toString()/toArray()/etc.) work unchanged.
#ifdef MESH25_DRILL
// How long this operator takes to NOTICE traffic in another room before
// switching over. Each station gets its own reaction band derived from its
// callsign (deterministic, unlike qHash which is seeded per process), plus
// jitter inside the band — so two stations watching the same room never
// switch at the same instant, which would read as fake on camera.
int MainWindow::noticeDelayMs() const
{
    unsigned sum = 0;
    for (QChar c : m_me) sum += c.unicode();
    const int band = sum % 3;                     // 0, 1 or 2
    return 1500 + band * 2000 + QRandomGenerator::global()->bounded(1500);
}

// A scripted chat line is TYPED into the real input box, keystroke by
// keystroke, then sent exactly as if the operator pressed Enter. The screen
// recording therefore shows a station being operated, not messages appearing
// from nowhere — the film trick, except the send is real. The text itself
// comes verbatim from the scenario; this code never composes a word.
void MainWindow::performScripted(const QJsonObject &action)
{
    const QString type = action.value("type").toString();

    // A beacon cue is exactly the operator pressing Beacon now: it goes out with
    // this station's own configured text and grid, so it places the station on
    // every network map the way a real beacon does.
    if (type == "beacon") { beaconNow(); return; }

    // A range test ping: stamped with where we are now (GPS fix or grid), and
    // the Range test window comes up so the operator sees the run.
    if (type == "range-ping") {
        RangeTestWindow *w = rangeWindow();
        w->show();
        QJsonObject a = action;
        if (a.value("pos").toString().isEmpty())
            a.insert("pos", gpsFixFresh() ? QString("%1,%2").arg(m_gpsLat, 0, 'f', 5).arg(m_gpsLon, 0, 'f', 5)
                                          : myGrid());
        engineCommand(a);
        return;
    }

    // A mail cue is acted in the Mail window: Compose opens, the fields are
    // typed, Send is clicked (the normal send path).
    if (type == "mail") {
        mailbox()->scriptedSend(action.value("to").toString(), action.value("subject").toString(),
                                action.value("body").toString());
        return;
    }

    // Only room/DM text is acted on screen; anything else goes straight to the
    // engine (none of it has a visible "typing" equivalent).
    if (type != "tx" || !m_input || !m_tabs) { engineCommand(action); return; }

    const QString to   = action.value("to").toString();
    const QString text = action.value("text").toString();
    if (text.isEmpty()) return;

    if (!m_typeTimer) {
        m_typeTimer = new QTimer(this);
        m_typeTimer->setSingleShot(true);
        connect(m_typeTimer, &QTimer::timeout, this, &MainWindow::typeNextChar);
    }
    m_typeTimer->stop();
    m_typeText = text;
    m_typePos  = 0;
    m_input->clear();

    if (activeChannelKey() != to) {
        // The message that cued us just landed in a room we are not looking
        // at. A human first NOTICES (the tab lights up), then clicks over,
        // then reads, then answers — so hold the whole sequence for this
        // station's own reaction beat before switching. No instant jumps.
        const QString room = to;
        QTimer::singleShot(noticeDelayMs(), this, [this, room] {
            if (m_typeText.isEmpty()) return;        // stopped meanwhile
            bool found = false;
            for (int i = 0; i < m_tabs->count(); ++i) {
                QWidget *w = m_tabs->widget(i);
                if (w && w->property("channel").toString() == room) {
                    m_tabs->setCurrentIndex(i); found = true; break;
                }
            }
            // A DM to a station with no tab yet: open its talk the way an
            // operator does (right-click > Message…), so the line takes the
            // path the GUI picks - never typed into the wrong room.
            if (!found && !isRoomTab(room)) openDmTo(room);
            else if (!found) { m_typeText.clear(); drillLog("cue to an unjoined room skipped: " + room); return; }
            startTypingAfterPause();
        });
        return;
    }
    startTypingAfterPause();
}

// Reading pause, then the keystrokes begin.
void MainWindow::startTypingAfterPause()
{
    m_typeTimer->start(1200 + QRandomGenerator::global()->bounded(1400));
}

void MainWindow::typeNextChar()
{
    if (m_typeText.isEmpty()) return;
    if (m_typePos < m_typeText.size()) {
        ++m_typePos;
        m_input->setText(m_typeText.left(m_typePos));
        // Human cadence: uneven keystrokes, a longer breath after punctuation
        // and word breaks.
        const QChar c = m_typeText.at(m_typePos - 1);
        int delay = 70 + QRandomGenerator::global()->bounded(110);
        if (c == ' ')                               delay += QRandomGenerator::global()->bounded(120);
        if (c == '.' || c == ',' || c == '?')       delay += 180 + QRandomGenerator::global()->bounded(240);
        m_typeTimer->start(delay);
        return;
    }
    // Line complete: a beat, then send through the ordinary path.
    m_typeText.clear();
    QTimer::singleShot(350 + QRandomGenerator::global()->bounded(450), this, [this] {
        sendCurrent();
    });
}

// Drill messages NEVER touch the UI: this window is recorded and must look
// exactly like a stock station. Everything goes to the log file instead.
void MainWindow::drillLog(const QString &text)
{
    const QString dir = mesh25::dataDir();
    QDir().mkpath(dir);
    QFile f(dir + "/scenario-" + (m_me.isEmpty() ? QStringLiteral("unknown") : m_me) + ".log");
    if (!f.open(QIODevice::Append | QIODevice::Text)) return;
    QTextStream ts(&f);
    ts << QDateTime::currentDateTime().toString(Qt::ISODate) << "  " << text << "\n";
}

#endif
// ---- station identity -----------------------------------------------------
// The SSID is this STATION; the callsign is the operator. A base left on air
// and a mobile that comes and goes are different stations to the mesh, but the
// same operator for signing — they share one Ed25519 key.

void MainWindow::setStationSsid()
{
    if (!m_engine) {
        setStatus("The engine is not running yet.", "#d08a2a");
        return;
    }
    bool ok = false;
    const int cur = m_ssid;
    const int v = QInputDialog::getInt(
        this, "Station SSID",
        QString("SSID for this station (0–15).\n\n"
                "Callsign %1 identifies you and holds your signing key.\n"
                "The SSID identifies THIS station, so a base and a mobile\n"
                "under one callsign are separate stations on the mesh.\n\n"
                "0 = no SSID   ·   e.g. 1 = base, 2 = mobile").arg(m_baseCall),
        cur, 0, 15, 1, &ok);
    if (!ok || v == cur) return;

    m_ssid = v;
    QSettings().setValue("station/ssid", v);

    // Re-identify live: myAddr() is the AX.25 source on every frame, so this
    // takes effect on the next transmission with no restart.
    m_engine->setIdentity(m_baseCall, m_ssid);
    m_me = m_ssid > 0 ? QString("%1-%2").arg(m_baseCall).arg(m_ssid) : m_baseCall;
    setWindowTitle(titleText());
    setStatus(QString("This station is now %1").arg(m_me), "#5ab887");
    appendSystem(activeChannelKey(),
                 QString("Station identity changed to %1. Parked mail is stored per "
                         "station, so anything held under the old address stays there.")
                     .arg(m_me));

#ifdef MESH25_DRILL
    // A loaded scenario was matched against the OLD identity — its cues would
    // now be for the wrong station, so make the operator reload it.
    if (m_scenario && m_scenario->state() != ScenarioRunner::State::Empty) {
        m_scenario->stop();
        drillLog("Stopped: station identity changed; reload the scenario.");
    }
#endif

}

#ifdef MESH25_DRILL
// ---- scripted drill -------------------------------------------------------
// A scenario is a fixed script: this station executes only the cues addressed
// to it, each gated on an engine event it actually observed. Nothing here can
// compose text — see ScenarioRunner.

void MainWindow::loadScenario()
{
    if (!m_engine) {
        drillLog("Load refused: the engine is not running yet.");
        return;
    }
    const QString file = QFileDialog::getOpenFileName(
        this, "Load scenario", QDir::homePath(), "Scenario (*.json);;All files (*)");
    if (file.isEmpty()) return;
    if (loadStress(file)) {                  // a stress test, not a scripted drill
        QJsonObject stop; stop.insert("type", "beacon"); stop.insert("action", "stop");
        engineCommand(stop);                 // beacons would skew the measurement
        return;
    }

    if (!m_scenario) {
        m_scenario = new ScenarioRunner(m_engine, this);
        connect(m_scenario, &ScenarioRunner::statusChanged, this, [this](const QString &t) {
            drillLog(t);
            // This station's part is over: a mail drill ends on the Inbox,
            // newest received mail open (once our last mail is delivered).
            if (m_mail && m_scenario->state() == ScenarioRunner::State::Finished)
                m_mail->endInInboxAfterDelivery();
            if (!drillActive()) startBeaconIfEnabled();   // take over: Beacon menu applies again
        });
        connect(m_scenario, &ScenarioRunner::logLine, this,
                [this](const QString &t) { drillLog(t); });
        m_scenario->setPerformer([this](const QJsonObject &a) { performScripted(a); });
    }

    QString err;
    if (!m_scenario->load(file, m_me, &err)) {
        drillLog("NOT LOADED: " + err);
        return;
    }
}

void MainWindow::rollScenario()
{
    if (m_stressArmed) { startStress(); return; }
    if (!m_scenario || m_scenario->state() == ScenarioRunner::State::Empty) {
        drillLog("Roll ignored: no scenario loaded.");
        return;
    }
    m_scenario->roll();
}

void MainWindow::stopScenario()
{
    if (m_stressFile || m_stressArmed) { stopStress(); return; }
    if (m_typeTimer) m_typeTimer->stop();
    m_typeText.clear();
    if (m_input) m_input->clear();
    if (!m_scenario) return;
    m_scenario->stop();
    if (!drillActive()) startBeaconIfEnabled();   // stopped: Beacon menu applies again
}
#endif

void MainWindow::onEngineEvent(const QString &type, const QVariantMap &data)
{
    if (type == "routes") { fillRoutes(data); return; }   // only the Routes view asks for it
    // Cluster frames carry raw bytes: handled here, BEFORE the JSON conversion
    // (QJson would mangle a QByteArray). They go to the peer, not the GUI.
    if (type == "cluster-heard") {
        if (m_remote)
            m_remote->sendToPeers("heard", QJsonObject{
                { "src",  data.value("src").toString() },
                { "dest", data.value("dest").toString() },
                { "info", QString::fromLatin1(data.value("info").toByteArray().toBase64()) } });
        return;
    }
    if (type == "cluster-roster-out") {
        if (m_remote)
            m_remote->sendToPeers("roster", QJsonObject{
                { "stations", QJsonArray::fromVariantList(data.value("stations").toList()) } });
        return;
    }
    handleEvent(type, QJsonObject::fromVariantMap(data));
#ifdef MESH25_DRILL
    // A loaded scenario watches the same event stream the GUI does, so its
    // cues fire on what this station actually heard.
    if (m_scenario) m_scenario->onEvent(type, data);
#endif
}

void MainWindow::handleEvent(const QString &type, const QJsonObject &o)
{
    // WX room lines — ours, received, gap-recovered — feed the alert
    // service's on-air suppression (an alert already heard is never re-sent).
    if (m_wx) m_wx->observe(type, o);
#ifdef MESH25_DRILL
    // Stress test, same standard as a drill: roll ONE station; every station
    // that has the stress file loaded starts on hearing the first STRESS line.
    if (m_stressArmed && type == "rx" && o.value("message").toString().startsWith("STRESS "))
        startStress();
    if (m_stressFile) stressLog(type, o);
#endif
    // --- APRS interop events (PLAN-aprs.md). The tab appears on the FIRST
    // packet heard and not a moment before: a net with no APRS around never
    // shows anything APRS. ---------------------------------------------------
    if (type.startsWith(QLatin1String("aprs-"))) {
        auto aprsTab = [this]() {
            if (!m_logs.contains("APRS")) {
                ensureTab("APRS", "APRS", true);
                appendSystem("APRS",
                    "APRS stations heard on this frequency. Their traffic is UNSIGNED "
                    "plain text — no Mesh25 keys, no verification. To message one, "
                    "start your line with its callsign:  VA2GWM-1 your text");
            }
        };
        if (type == "aprs-pos") {
            const QString call = o.value("call").toString();
            if (call.isEmpty()) return;
            QVariantMap st;
            st.insert("lat", o.value("lat").toDouble());
            st.insert("lon", o.value("lon").toDouble());
            st.insert("comment", o.value("comment").toString());
            st.insert("symbol", o.value("symbol").toString());
            st.insert("ms", QDateTime::currentMSecsSinceEpoch());
            const bool fresh = !m_aprsStations.contains(call);
            m_aprsStations.insert(call, st);
            aprsTab();
            QString line = QString("%1 · %2, %3").arg(call)
                .arg(o.value("lat").toDouble(), 0, 'f', 5)
                .arg(o.value("lon").toDouble(), 0, 'f', 5);
            if (o.value("speed").toDouble(-1) >= 0.5)
                line += QString(" · %1 kn").arg(o.value("speed").toDouble(), 0, 'f', 0);
            if (!o.value("comment").toString().isEmpty())
                line += " · " + o.value("comment").toString();
            if (fresh) line += "   — new APRS station, now on the map";
            appendSystem("APRS", line);
            pushNetMap();
            return;
        }
        if (type == "aprs-msg") {
            aprsTab();
            const bool forUs = o.value("forUs").toBool();
            const QString meta = o.value("bulletin").toBool() ? "APRS bulletin"
                               : forUs ? "APRS — to you, ack sent"
                                       : "APRS — to " + o.value("to").toString();
            appendMessage("APRS", o.value("from").toString(),
                          o.value("text").toString(), meta, false);
            return;
        }
        if (type == "aprs-msg-sent") {
            aprsTab();
            if (o.value("try").toInt() <= 1)
                appendMessage("APRS", m_me,
                    QString("→ %1: %2").arg(o.value("to").toString(),
                                            o.value("text").toString()),
                    "APRS — waiting for ack", true);
            else
                appendSystem("APRS", QString("still no ack from %1 — try %2/3")
                    .arg(o.value("to").toString()).arg(o.value("try").toInt()));
            return;
        }
        if (type == "aprs-msg-acked") {
            appendSystem("APRS", QString("✔ %1 acknowledged your message")
                                     .arg(o.value("to").toString()));
            return;
        }
        if (type == "aprs-msg-rejected") {
            appendSystem("APRS", QString("✖ %1 REJECTED your message")
                                     .arg(o.value("to").toString()));
            return;
        }
        if (type == "aprs-ack-unmatched") {
            aprsTab();
            appendSystem("APRS", QString("%1 sent %2 '%3' but no message of "
                "ours is waiting for it (a late ack, or an id form the match "
                "missed — report it)")
                .arg(o.value("from").toString(),
                     o.value("rej").toBool() ? "a REJECT" : "an ack",
                     o.value("id").toString()));
            return;
        }
        if (type == "aprs-msg-failed") {
            aprsTab();
            appendSystem("APRS", QString("✖ to %1: %2 — \"%3\"")
                .arg(o.value("to").toString(), o.value("why").toString(),
                     o.value("text").toString()));
            return;
        }
        if (type == "aprs-raw") {
            aprsTab();
            appendSystem("APRS", QString("%1 status: %2")
                .arg(o.value("call").toString(), o.value("text").toString()));
            return;
        }
        if (type == "aprs-state") return;   // our own switch echoed back
    }

    if (type == "ready") {
        // The radio's frame limit, from the mode (--max-frame / MESH25_MAX_FRAME).
        if (const int mf = qEnvironmentVariableIntValue("MESH25_MAX_FRAME"); mf > 0)
            sendCmd(QJsonObject{ {"type", "max-frame"}, {"bytes", mf} });
        const QString call = o.value("callsign").toString();
        const int ssid = o.value("ssid").toInt(0);
        // Prefer the engine's own routing address when it reports one.
        const QString addr = o.value("addr").toString();
        m_me = !addr.isEmpty() ? addr
                               : (ssid > 0 ? QString("%1-%2").arg(call).arg(ssid) : call);
        const bool signing = o.value("signing").toBool(false);
        setWindowTitle(titleText());
        setStatus(QString("Ready as %1%2")
                      .arg(m_me, signing ? "  (signing on)" : "  (unsigned)"), Mesh25Theme::accent());
        if (m_remote) m_remote->setIdentity(m_me, myGrid());
        if (m_cot) {
            m_cot->setLocalCall(m_me, !m_me.isEmpty() && !m_me.startsWith("N0CALL"));
            feedCot();
        }
#ifdef MESH25_NOBEACONS
        drillLog("drill build: automatic beacons OFF (--nobeacons) - Ctrl+B / scenario cues only");
#endif
        for (const auto &r : kDefaultRooms) {
            const QString code = QString::fromLatin1(r.code);
            if (code != "CQ") {
                QJsonObject cmd;
                cmd.insert("type", "join");
                cmd.insert("room", code);
                engineCommand(cmd);
            }
        }
        m_ready = true;
        startBeaconIfEnabled();
        // "Beacon on startup": announce presence once when the mode comes up.
        // Continuous beaconing (if enabled) already beacons at start, so only
        // fire the one-shot when continuous mode is off.
#ifndef MESH25_DRILL
        if (m_beaconAtStart && !m_beaconEnabled)
            beaconNow();
#endif
        // Restore mailbox-host mode across a bridge (re)spawn.
        if (m_parkHostEnabled) {
            QJsonObject pc;
            pc.insert("type", "parking");
            pc.insert("enabled", true);
            engineCommand(pc);
        }
        // APRS interop survives a bridge (re)spawn the same way.
        if (m_aprsOn)
            engineCommand(QJsonObject{ {"type", "aprs"}, {"on", true} });
        // WX alert service enabled: this station serves the WX room.
        if (m_wx && m_wx->enabled()) {
            m_wx->setJitterSeed(m_me);
            joinRoom(QStringLiteral("WX"));
        }
    }
    else if (type == "beacon") {
        const QString from = o.value("from").toString();
        const QString text = o.value("text").toString();
        const QString grid = o.value("grid").toString();
        QStringList neigh;
        const QJsonArray na = o.value("neighbors").toArray();
        for (const QJsonValue &v : na) neigh << v.toString();
        if (!from.isEmpty() && from != m_me) {
            upsertStation(from, text, grid, neigh);
            pushNetMap();   // even with the map CLOSED: the hidden window records
                        // trails (walk 2026-12-13 was lost to the old gate)
        }
    }
    else if (type == "beacon-sent") {
        // our own beacon went out — no roster entry (we don't list ourselves)
    }
    else if (type == "objects") {
        // SAR objects, the full list (engine-owned store): map markers + ATAK.
        m_mapObjects = o.value("list").toArray().toVariantList();
        if (m_netmap) m_netmap->setObjects(m_mapObjects);
        if (m_mapWin) m_mapWin->setObjects(m_mapObjects);
        if (m_cot) m_cot->setObjects(m_mapObjects);
    }
    else if (type == "object-heard") {
        appendSystem("CQ", QString("⌖ SAR object reported by %1: %2 (%3) at %4, %5")
            .arg(o.value("foundBy").toString(), o.value("type").toString(),
                 o.value("category").toString(),
                 QString::number(o.value("lat").toDouble(), 'f', 5),
                 QString::number(o.value("lon").toDouble(), 'f', 5)));
    }
    else if (type == "object-deleted") {
        appendSystem("CQ", QString("⌖ SAR object deleted by %1")
            .arg(o.value("by").toString()));
    }
    else if (type == "grid") {
        // A station's position learned through the net (a neighbour's beacon
        // report or gossip): it can now sit at its true spot on the map.
        m_reportedGrid.insert(o.value("call").toString().toUpper(),
                              o.value("grid").toString());
        refreshRoster();
        pushNetMap();   // even with the map CLOSED: the hidden window records
                        // trails (walk 2026-12-13 was lost to the old gate)
    }
    else if (type == "cluster-roster") {
        // The other band's stations: on this roster too — ONE station, one view.
        for (const QJsonValue &v : o.value("stations").toArray()) {
            const QJsonObject st = v.toObject();
            upsertStation(st.value("call").toString(), QStringLiteral("(other band)"),
                          st.value("grid").toString(), QStringList());
        }
        pushNetMap();   // even with the map CLOSED: the hidden window records
                        // trails (walk 2026-12-13 was lost to the old gate)
    }
    else if (type == "cluster-bridged") {
        ++m_clusterBridged;
        refreshClusterLabels();
    }
    else if (type == "cluster") {
        appendSystem("CQ", o.value("on").toBool()
                     ? QString("📡 Cluster link up — this station now spans both bands.")
                     : QString("📡 Cluster link down — this band only."));
        refreshClusterLabels();
    }
    else if (type == "mail") {
        const QString from = o.value("from").toString();
        const QString parkedVia = o.value("parkedVia").toString();
        mailbox()->addIncoming(from, o.value("subject").toString(),
                               o.value("body").toString(),
                               o.value("verification").toString(),
                               (qint64) o.value("ts").toDouble(), parkedVia);
        // addIncoming() → save() → MailWindow::changed() → remoteMailSyncSoon(),
        // so the head's inbox updates from the full mailsync; no per-item push.
        markHeard(from);
        setStatus(parkedVia.isEmpty()
                      ? QString("✉ New mail from %1 — Ctrl+M to open").arg(from)
                      : QString("✉ Mail from %1 (parked via %2) — Ctrl+M").arg(from, parkedVia), "#6cb6ff");
#ifdef MESH25_DRILL
        // During a drill the operator "notices" the new mail after a beat and
        // opens it - the Inbox comes forward with the new message shown.
        if (m_scenario && (m_scenario->state() == ScenarioRunner::State::Armed
                           || m_scenario->state() == ScenarioRunner::State::Running))
            QTimer::singleShot(noticeDelayMs(), this, [this] { mailbox()->revealNewestInbox(); });
#endif
    }
    else if (type == "mail-sent") {
        // Composed mail is already in Sent; a scripted one gets filed here.
        mailbox()->recordSent(o.value("to").toString(), o.value("id").toString(),
                              o.value("subject").toString(), o.value("body").toString(),
                              o.value("mesh").toBool());
    }
    else if (type == "mail-ack") {
        mailbox()->markAcked(o.value("id").toString());
    }
    // ---- Mail parking (store-and-forward) --------------------------------
    else if (type == "park-sent") {        // our message reached the host's air
        setStatus(QString("📦 Parking \"%1\" at %2…")
                      .arg(o.value("subject").toString(), o.value("host").toString()), "#6cb6ff");
    }
    else if (type == "park-ack") {         // host confirmed it is holding it
        setStatus(QString("📦 %1 is holding your mail (awaiting pickup)")
                      .arg(o.value("host").toString()), Mesh25Theme::accent());
    }
    else if (type == "park-delivered") {   // recipient picked it up from the host
        mailbox()->markAcked(o.value("id").toString());
        setStatus(QString("✓ %1 picked up your parked mail")
                      .arg(o.value("to").toString()), Mesh25Theme::accent());
    }
    else if (type == "park-waiting") {     // a host is holding mail for US
        const QString host = o.value("host").toString();
        m_lastParkHost = host;
        if (m_requestParkAction) m_requestParkAction->setEnabled(true);
        setStatus(QString("📬 %1 is holding mail for you — Mail ▸ Request my parked mail").arg(host), "#e0a33a");
    }
    else if (type == "park-mode") {        // our host mode toggled (echo / self-park)
        const bool en = o.value("enabled").toBool();
        m_parkHostEnabled = en;
        if (m_parkHostAction) {
            m_parkHostAction->blockSignals(true);
            m_parkHostAction->setChecked(en);
            m_parkHostAction->blockSignals(false);
        }
        setStatus(en ? QString("🏦 Mailbox station ON — holding %1 message(s)").arg(o.value("holding").toInt())
                     : "Mailbox station off", en ? Mesh25Theme::accent() : "#888");
    }
    else if (type == "park-stored") {      // we (host) accepted / self-parked mail
        setStatus(QString("🏦 Holding mail from %1 for %2")
                      .arg(o.value("from").toString(), o.value("to").toString()), "#6cb6ff");
        if (m_mail) { QJsonObject q; q.insert("type", "park-list"); engineCommand(q); }
    }
    else if (type == "park-held") {        // host store contents (reply to park-list) -> Park folder
        mailbox()->setParkItems(o.value("items").toArray());
    }
    else if (type == "park-purged" || type == "park-served") {
        if (m_mail) { QJsonObject q; q.insert("type", "park-list"); engineCommand(q); }
    }
    else if (type == "park-announced" || type == "park-requested"
             || type == "park-status" || type == "park-status-sent") {
        // bookkeeping — no user-facing action needed
    }
    // ---- public-key exchange ---------------------------------------------
    else if (type == "keys") {              // key list for the Keys window
        populateKeys(o);
    }
    else if (type == "key-generated") {
        setStatus(QString("🆕 Created your signing key %1 (%2)")
                      .arg(o.value("call").toString(), o.value("fingerprint").toString()), Mesh25Theme::accent());
    }
    else if (type == "identity-exported") {
        if (o.value("ok").toBool())
            setStatus(QString("⬆ Identity exported to %1 — import it on your other station")
                          .arg(o.value("path").toString()), Mesh25Theme::accent());
        else
            setStatus("⚠ Identity export failed (check the path/permissions)", "#cc4444");
    }
    else if (type == "identity-imported") {
        if (o.value("ok").toBool())
            setStatus(QString("⬇ Identity imported (fingerprint %1) — this station now signs with it")
                          .arg(o.value("fingerprint").toString()), Mesh25Theme::accent());
        else
            setStatus("⚠ Identity import failed (not a valid keystore file?)", "#cc4444");
    }
    else if (type == "key-learned") {
        setStatus(QString("🔑 Learned %1's key (%2) — its messages now verify")
                      .arg(o.value("from").toString(), o.value("fingerprint").toString()), Mesh25Theme::accent());
        if (m_keysWin && m_keysWin->isVisible()) { QJsonObject q; q.insert("type","keys-list"); engineCommand(q); }
    }
    else if (type == "key-verified") {
        setStatus(QString("🔐 %1's key marked VERIFIED").arg(o.value("call").toString()), Mesh25Theme::accent());
        if (m_keysWin && m_keysWin->isVisible()) { QJsonObject q; q.insert("type","keys-list"); engineCommand(q); }
    }
    else if (type == "key-requested") {
        setStatus(QString("🔑 Requesting %1's key…").arg(o.value("to").toString()), "#6cb6ff");
    }
    else if (type == "key-served") {       // we answered someone's key request
        if (o.value("nokey").toBool())
            setStatus(QString("⚠ %1 asked for my key but I have none — generate one (Keys ▸ Key management)")
                          .arg(o.value("to").toString()), "#cc4444");
        else
            setStatus(QString("🔑 Sent my key to %1").arg(o.value("to").toString()), "#6cb6ff");
    }
    else if (type == "key-changed") {       // a known callsign presents a DIFFERENT key
        const QString from = o.value("from").toString();
        const QString fp   = o.value("fingerprint").toString();
        setStatus(QString("⚠ %1's signing key CHANGED (new %2)").arg(from, fp), "#cc4444");
        const auto r = QMessageBox::warning(this, "Station key changed",
            QString("%1's signing key no longer matches the one you had.\n\n"
                    "New fingerprint:  %2\n\n"
                    "Normal if they re-installed — but it could be an impostor. "
                    "Accept only if you trust it (e.g. confirmed by voice).\n\n"
                    "Accept %1's new key?").arg(from, fp),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (r == QMessageBox::Yes) {
            QJsonObject cmd;
            cmd.insert("type", "key-accept");
            cmd.insert("call", from);
            cmd.insert("newkey", o.value("newkey").toString());
            engineCommand(cmd);
        }
    }
    else if (type == "pathfinder-reply") {
        const QString target = o.value("target").toString();
        const QString responder = o.value("from").toString();
        // Record "responder can reach target" + make sure the responder shows
        // as a direct station (we heard its reply) — then reflect it in the tree.
        if (!responder.isEmpty() && !target.isEmpty() && responder != m_me) {
            m_pathReach[responder].insert(target);
            if (!m_stations.contains(responder)) {
                Station &st = m_stations[responder];
                st.lastHeard = QDateTime::currentDateTime();
            }
            refreshRoster();
        }
        // A search without SSID is answered with the exact station heard.
        const bool forOurSearch = target == m_pathTarget
            || (!m_pathTarget.contains('-') && target.section('-', 0, 0) == m_pathTarget);
        if (m_pathList && forOurSearch) {
            const QString from = o.value("from").toString();
            const int age = o.value("ageSec").toInt(0);
            QString ageStr = age <= 0 ? "direct — hears your query"
                           : age < 60  ? QString("heard %1s ago").arg(age)
                                       : QString("heard %1m ago").arg(age / 60);
            if (target != m_pathTarget) ageStr += QString(" (as %1)").arg(target);
            // Update existing row for this responder, else add one.
            QListWidgetItem *found = nullptr;
            for (int i = 0; i < m_pathList->count(); ++i)
                if (m_pathList->item(i)->data(Qt::UserRole).toString() == from)
                    found = m_pathList->item(i);
            const QString label = QString("%1   —   %2").arg(from, ageStr);
            if (found) found->setText(label);
            else {
                QListWidgetItem *it = new QListWidgetItem(label, m_pathList);
                it->setData(Qt::UserRole, from);
            }
        }
    }
    else if (type == "relayed-msg") {
        // A message relayed to us — show it in a tab for the ORIGIN, "via" tagged.
        const QString origin = o.value("origin").toString();
        const QString via    = o.value("via").toString();
        const QString text   = o.value("text").toString();
        const QString v      = o.value("verification").toString();
        if (!origin.isEmpty()) {
            ensureTab(origin, origin, /*closable=*/true);
            setTabRelay(origin, via);        // answer back through the same relay
            QString meta = QString("%1 · via %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss"), via);
            const QString badge = verifyBadge(v);
            if (!badge.isEmpty()) meta += " · " + badge;
            appendMessage(origin, origin, text, meta, /*mine=*/false);
            markUnread(origin);
            markHeard(via);           // the relay is the station we heard directly
            if (!origin.isEmpty()) m_pathReach[via].insert(origin);  // origin reachable via it
        }
    }
    else if (type == "dm-acked") {
        const bool late = o.value("late").toBool();
        setDmStatus(o.value("channel").toString(), o.value("day").toString(), o.value("seq").toInt(),
                    late ? "✓ delivered (late)" : "✓ delivered");
        if (late)                                 // it had shown ✗ — say it came through
            appendSystem(o.value("channel").toString(),
                         QString("#%1 was delivered after all — %2 got it and acknowledged.")
                             .arg(o.value("seq").toInt()).arg(o.value("channel").toString()));
    }
    else if (type == "dm-hop") {            // the relay was heard passing our line on
        setDmStatus(o.value("channel").toString(), o.value("day").toString(), o.value("seq").toInt(),
                    "↪ at " + o.value("via").toString());
    }
    else if (type == "dm-retry") {
        setDmStatus(o.value("channel").toString(), o.value("day").toString(), o.value("seq").toInt(),
                    QString("↻ resent %1/%2").arg(o.value("try").toInt()).arg(o.value("of").toInt()));
    }
    else if (type == "dm-failed") {
        setDmStatus(o.value("channel").toString(), o.value("day").toString(), o.value("seq").toInt(),
                    "✗ not delivered");
        appendSystem(o.value("channel").toString(),
                     QString("#%1 was not delivered (no ACK after %2 tries) — try SMA#%1 later, "
                             "or another way to reach the station.")
                         .arg(o.value("seq").toInt()).arg(o.value("tries").toInt()));
    }
    else if (type == "relay-sent") {
        // Our relayed message: in a DM tab for the target, like any DM we send.
        const QString target = o.value("target").toString();
        const QString via    = o.value("via").toString();
        if (!target.isEmpty()) {
            ensureTab(target, target, /*closable=*/true);
            setTabRelay(target, via);
            appendMessage(target, m_me, o.value("text").toString(),
                          QString("%1 · via %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss"), via),
                          /*mine=*/true);
        }
        setStatus(QString("Relayed to %1 via %2").arg(target, via), Mesh25Theme::accent());
    }
    else if (type == "relayed-out") {
        setStatus(QString("↪ Relayed %1 → %2 (you helped the net)")
                      .arg(o.value("origin").toString(), o.value("target").toString()), "#6cb6ff");
    }
    else if (type == "link-failed" && o.value("down").toBool()) {
        // Route health: a hop that lost DMs is out of the routes. A talk that
        // used it as its relay drops it; the next line picks another way.
        const QString a = o.value("from").toString().toUpper(), b = o.value("to").toString().toUpper();
        const QString me = m_me.toUpper();
        for (const QString &c : m_tabRelay.keys()) {
            const QString r = m_tabRelay.value(c).toUpper();
            if ((a == me && b == r) || (a == r && b == c.toUpper())) {
                m_tabRelay.remove(c);
                appendSystem(c, QString("Lines through %1 were not delivered — the next one looks for another way.").arg(r));
            }
        }
        if (a == me) appendSystem(activeChannelKey(), QString("Route health: %1 does not seem to hear us lately — left out of routes.").arg(b));
    }
    else if (type == "tx-failed") {
        const qint64 t = QDateTime::currentMSecsSinceEpoch();
        if (t - m_txFailNoted > 20000) {
            m_txFailNoted = t;
            appendSystem(activeChannelKey(), QString("⚠ NOT SENT — the KISS TNC is not ready (%1).")
                                                 .arg(o.value("why").toString()));
        }
        showKissBar(true, o.value("why").toString());
    }
    else if (type == "range-sent") {
        rangeWindow()->onSent(o.toVariantMap());
    }
    else if (type == "range-rx") {
        RangeTestWindow *w = rangeWindow();
        w->onRx(o.toVariantMap());
        if (!w->isVisible())
            setStatus(QString("Range test: ping #%1 of %2 from %3 — Network ▸ Range test…")
                          .arg(o.value("n").toInt()).arg(o.value("of").toInt()).arg(o.value("from").toString()), "#6cb6ff");
    }
    else if (type == "trace-sent") {
        traceLine(QString("Tracing %1…").arg(o.value("target").toString()), "#6cb6ff");
    }
    else if (type == "trace-result") {
        const QString t = o.value("target").toString();
        const QStringList fwd = o.value("forward").toString().split(',', Qt::SkipEmptyParts);
        const QStringList back = o.value("back").toString().split(',', Qt::SkipEmptyParts);
        QStringList there = QStringList{ m_me } + fwd + QStringList{ t };
        QStringList home = QStringList{ t } + back + QStringList{ m_me };
        auto hops = [](const QStringList &r) {
            return r.isEmpty() ? QString("direct") : QString("%1 relay%2").arg(r.size()).arg(r.size() > 1 ? "s" : "");
        };
        traceLine(QString("%1 answered in %2 s\n   there: %3  (%4)\n   back:  %5  (%6)")
                      .arg(t).arg(o.value("ms").toDouble() / 1000.0, 0, 'f', 1)
                      .arg(there.join(" → "), hops(fwd), home.join(" → "), hops(back)), Mesh25Theme::accent());
        setStatus(QString("Traceroute: %1 — there %2, back %3").arg(t, hops(fwd), hops(back)), Mesh25Theme::accent());
    }
    else if (type == "trace-timeout") {
        traceLine(QString("%1: no answer (not on the air, or out of reach).").arg(o.value("target").toString()), "#ff6b6b");
    }
    else if (type == "trace-answered") {
        setStatus(QString("Traceroute from %1 answered.").arg(o.value("from").toString()), "#6cb6ff");
    }
    else if (type == "pathfinder-sent") {
        setStatus(QString("Pathfinder: asking who can reach %1…").arg(o.value("target").toString()), "#6cb6ff");
    }
    else if (type == "mesh-msg") {
        // A routed message delivered to us — show in a tab for the origin,
        // tagged with the relay path it travelled.
        const QString origin = o.value("origin").toString();
        const QString text   = o.value("text").toString();
        const QString path   = o.value("path").toString();
        const QString via    = o.value("via").toString();
        const QString v      = o.value("verification").toString();
        if (!origin.isEmpty()) {
            ensureTab(origin, origin, /*closable=*/true);
            QString meta = QDateTime::currentDateTime().toString("HH:mm:ss")
                         + (path.isEmpty() ? " · via mesh" : QString(" · via mesh: %1").arg(path));
            const QString badge = verifyBadge(v);
            if (!badge.isEmpty()) meta += " · " + badge;
            appendMessage(origin, origin, text, meta, /*mine=*/false);
            markUnread(origin);
            markHeard(via);          // the relay/sender we heard directly
        }
    }
    else if (type == "mesh-sent") {
        const QString id = o.value("id").toString();
        const QString dest = o.value("dest").toString();
        if (!id.isEmpty()) m_meshPending.insert(id, dest);   // await delivery ack
        setStatus(QString("Mesh → %1 — ⏳ pending delivery…").arg(dest), "#e0a33a");
    }
    else if (type == "mesh-ack") {
        // Our routed message was delivered and acked back across the hops.
        const QString id   = o.value("id").toString();
        const QString from = o.value("from").toString();
        const QString dest = m_meshPending.take(id);
        if (!dest.isEmpty()) {
            appendSystem(dest, QString("✓ Delivered to %1 (mesh, acked)").arg(dest));
            setStatus(QString("✓ Mesh delivered to %1").arg(dest), Mesh25Theme::accent());
        } else {
            setStatus(QString("✓ Mesh ack from %1").arg(from), Mesh25Theme::accent());
        }
    }
    else if (type == "mesh-relayed") {
        setStatus(QString("↪ Relayed mesh %1 → %2 (you forwarded)")
                      .arg(o.value("origin").toString(), o.value("dest").toString()), "#6cb6ff");
    }
    else if (type == "mesh-relay-cancelled") {
        setStatus(QString("↩ Relay cancelled — %1 forwarded it first")
                      .arg(o.value("by").toString()), "#888");
    }
    else if (type == "rooms") {
        const QJsonArray rooms = o.value("rooms").toArray();
        for (const QJsonValue &r : rooms) {
            const QString name = r.toString();
            ensureTab(name, roomDisplay(name), /*closable=*/ !m_defaultCodes.contains(name));
        }
    }
    else if (type == "status") {
        const QString state = o.value("state").toString();
        if (state == "open") {
            showKissBar(false);
            setStatus("TNC open — on air", Mesh25Theme::accent());
            m_send->setEnabled(true);
            m_input->setEnabled(true);
            m_input->setFocus();
        } else if (state == "close") {
            if (!m_kissManual) m_kissDrops.append(QDateTime::currentMSecsSinceEpoch());
            showKissBar(true, m_tnc ? m_tnc->status() : QString());
            setStatus("TNC connection closed", "#cc4444");
            m_send->setEnabled(false);
            m_input->setEnabled(false);
        } else if (state == "tnc-error") {
            setStatus(QString("TNC error: %1").arg(o.value("error").toString()), "#cc4444");
        }
    }
    else if (type == "rx") {
        const QString from    = o.value("from").toString();
        const QString msg     = o.value("message").toString();
        const QString kind    = o.value("kind").toString();
        // DM: key the tab by the FULL peer address (with SSID), not the base
        // call the engine groups DMs under. Replying to the base ("VA2OPS")
        // finds no such station and floods to the mesh; replying to the full
        // address ("VA2OPS-7") resolves to a direct hop when we hear it — the
        // fix for a cluster re-advertising a directly-heard station.
        const QString channel = (kind == "dm" && !from.isEmpty())
                                ? from : o.value("channel").toString();
        const QString v       = o.value("verification").toString();
        const QString display = (kind == "dm") ? from : roomDisplay(channel);
        ensureTab(channel, display, /*closable=*/ !m_defaultCodes.contains(channel));

        // Echo ROOM chat into TAK GeoChat (DMs stay private, never shown to
        // the tablets); sendChat self-gates on a device being connected.
        if (m_cot && kind != "dm") m_cot->sendChat(from.toUpper(), msg);

        // A late line shows when its author said it, not when it was recovered.
        const qint64 saidAt = (qint64) o.value("sent").toDouble();
        QString meta = (o.value("late").toBool() && saidAt > 0
                            ? QDateTime::fromMSecsSinceEpoch(saidAt).toLocalTime()
                            : QDateTime::currentDateTime()).toString("HH:mm:ss");
        if (o.value("seq").toInt() > 0) meta += QString(" · #%1").arg(o.value("seq").toInt());
        const QString badge = verifyBadge(v);
        if (!badge.isEmpty()) meta += " · " + badge;
        const QString via = o.value("via").toString();     // a resend relayed by another station
        if (!via.isEmpty()) {
            meta += " · via " + via;
            // Only pin the relay if we do NOT hear this station directly. If we
            // do (e.g. a cluster bridged a copy but the author is our direct
            // neighbour), reply direct and drop any stale relay.
            if (kind == "dm") {
                if (directReachable(from)) { if (m_tabRelay.contains(from)) setTabRelay(from, QString()); }
                else                       setTabRelay(from, via);
            }
        }
        else if (kind == "dm") {
            meta += " · direct";                           // say it: direct or via a relay
            // Heard directly proves only from -> us. Reply direct only once
            // we know from hears US; until then keep answering via the relay.
            if (m_tabRelay.contains(from)) {
                if (directConfirmed(from)) {
                    setTabRelay(from, QString());
                } else if (!m_oneWayNoted.contains(from)) {
                    m_oneWayNoted.insert(from);
                    appendSystem(from, QString("%1 is heard here directly, but has not been seen hearing "
                                               "this station — replies still go via %2.")
                                           .arg(from, m_tabRelay.value(from)));
                }
            }
        }
        const QString day = o.value("day").toString();
        const int seq = o.value("seq").toInt();
        const qint64 sent = (qint64) o.value("sent").toDouble();   // author's clock, 0 = unknown
        if (o.value("late").toBool()) {
            Msg m; m.who = from; m.text = msg; m.meta = meta; m.mine = false;
            m.origin = from; m.day = day; m.seq = seq; m.state = MsgLate; m.at = sent;
            showLate(channel, m);
        } else {
            appendMessage(channel, from, msg, meta, /*mine=*/false, from, day, seq, sent);
        }
        markUnread(channel);
        markHeard(via.isEmpty() ? from : via);   // whoever we actually heard → roster/map

#ifdef MESH25_DRILL
        // During a drill, traffic arriving in a background room pulls that tab
        // into focus after a beat — the way an operator sitting on CQ notices
        // the WX room light up and clicks over. Scenario runs only, so normal
        // operation keeps its tab discipline.
        if (m_scenario
            && (m_scenario->state() == ScenarioRunner::State::Armed
                || m_scenario->state() == ScenarioRunner::State::Running)
            && kind == "room" && activeChannelKey() != channel) {
            QTimer::singleShot(noticeDelayMs(), this, [this, channel] {
                if (!m_tabs) return;
                if (activeChannelKey() == channel) return;   // already there
                for (int i = 0; i < m_tabs->count(); ++i) {
                    QWidget *w = m_tabs->widget(i);
                    if (w && w->property("channel").toString() == channel) {
                        m_tabs->setCurrentIndex(i);
                        break;
                    }
                }
            });
        }
#endif
    }
    else if (type == "tx") {
        const QString msg     = o.value("message").toString();
        const QString channel = o.value("channel").toString();
        ensureTab(channel, roomDisplay(channel), /*closable=*/ !m_defaultCodes.contains(channel));
        // Our own room chat shows on the tablets too (the bridge's loop guard
        // eats the echo of a line the ATAK operator just typed).
        if (m_cot && o.value("kind").toString() != "dm" && !msg.isEmpty())
            m_cot->sendChat(m_me.toUpper(), msg);
        const QString qid = o.value("qid").toString();
        if (!qid.isEmpty()) {                 // a held line has gone out: drop its "waiting" copy
            for (auto it = m_history.begin(); it != m_history.end(); ++it)
                for (int i = 0; i < it.value().size(); ++i)
                    if (it.value()[i].qid == qid) { it.value().removeAt(i); renderChannel(it.key()); break; }
        }
        if (o.contains("waiting")) { m_waiting = o.value("waiting").toInt(); updatePaceHint(); }
        QString when = QDateTime::currentDateTime().toString("HH:mm:ss");
        const int seq = o.value("seq").toInt();
        if (seq > 0) when += QString(" · #%1").arg(seq);
        if (!o.value("via").toString().isEmpty()) when += " · via " + o.value("via").toString();
        if (o.value("ack").toBool()) when += " · ⏳";       // a DM: waiting for its ACK
        appendMessage(channel, m_me.isEmpty() ? "me" : m_me, msg, when, /*mine=*/true,
                      m_me, o.value("day").toString(), seq);
    }
    else if (type == "queued") {              // the frequency is busy: our line waits
        const QString channel = o.value("channel").toString();
        ensureTab(channel, roomDisplay(channel), /*closable=*/ !m_defaultCodes.contains(channel));
        Msg m;
        m.who = m_me.isEmpty() ? "me" : m_me; m.mine = true;
        m.text = o.value("message").toString();
        m.meta = "⏳ waiting for the frequency to clear";
        m.state = MsgWaiting; m.qid = o.value("qid").toString();
        m.at = QDateTime::currentMSecsSinceEpoch();
        m_history[channel].append(m);
        renderChannel(channel);
        m_waiting = o.value("waiting").toInt();
        m_paceState = o.value("state").toString();
        updatePaceHint();
    }
    else if (type == "unqueued") {
        const QString qid = o.value("qid").toString();
        for (auto it = m_history.begin(); it != m_history.end(); ++it)
            for (int i = 0; i < it.value().size(); ++i)
                if (it.value()[i].qid == qid) { it.value().removeAt(i); renderChannel(it.key()); break; }
        m_waiting = o.value("waiting").toInt();
        updatePaceHint();
    }
    else if (type == "channel") {
        m_paceState = o.value("state").toString();
        m_waiting = o.value("waiting").toInt();
        updatePaceHint();
    }
    else if (type == "resend-done") {
        const QString room = o.value("room").toString();
        QStringList sent, missing;
        for (const QJsonValue &v : o.value("sent").toArray()) sent << "#" + v.toString();
        for (const QJsonValue &v : o.value("missing").toArray()) missing << "#" + v.toString();
        const QString origin = o.value("origin").toString();
        const QString whose = (origin == m_me) ? QString() : QString(" (%1's)").arg(origin);
        QString key = room;
        for (auto it = m_logs.constBegin(); it != m_logs.constEnd(); ++it)
            if (it.key().compare(room, Qt::CaseInsensitive) == 0) { key = it.key(); break; }
        if (!sent.isEmpty())
            appendSystem(key, QString("↻ sent again%1: %2").arg(whose, sent.join(' ')));
        if (!missing.isEmpty())
            appendSystem(key, QString("↻ not held here%1: %2").arg(whose, missing.join(' ')));
    }
    else if (type == "chat-gap") {
        showGap(o.value("channel").toString(), o.value("from").toString(), o.value("day").toString(),
                o.value("seq").toInt(), o.value("before").toInt());
    }
    else if (type == "chat-lost") {
        showLost(o.value("channel").toString(), o.value("from").toString(),
                 o.value("day").toString(), o.value("seq").toInt());
    }
    else if (type == "qrt") {
        QStringList channels;
        for (const QJsonValue &v : o.value("channels").toArray()) channels << v.toString();
        showQrt(o.value("from").toString(), channels);
    }
    else if (type == "qrt-done") {
        finishSignOff();
    }
    else if (type == "error") {
        appendSystem(activeChannelKey(), QString("[error] %1").arg(o.value("error").toString()));
    }
}

// ---- numbered chat: holes, late lines, sign-offs ---------------------------

int MainWindow::findSeq(const QString &channelKey, const QString &origin, const QString &day,
                        int seq, bool placeholderOnly) const
{
    const QList<Msg> &hist = m_history.value(channelKey);
    for (int i = hist.size() - 1; i >= 0; --i) {
        const Msg &m = hist[i];
        if (m.seq != seq || m.origin != origin || m.day != day) continue;
        if (placeholderOnly && m.state != MsgMissing && m.state != MsgLost) continue;
        return i;
    }
    return -1;
}

void MainWindow::showGap(const QString &channelKey, const QString &origin, const QString &day,
                         int seq, int beforeSeq)
{
    if (!m_logs.contains(channelKey) || findSeq(channelKey, origin, day, seq, false) >= 0) return;
    Msg m;
    m.who = origin; m.origin = origin; m.day = day; m.seq = seq; m.state = MsgMissing;
    m.text = QString("⋯ message #%1 from %2 missing — requesting…").arg(seq).arg(origin);
    QList<Msg> &hist = m_history[channelKey];
    const int at = beforeSeq > 0 ? findSeq(channelKey, origin, day, beforeSeq, false) : -1;
    if (at >= 0) hist.insert(at, m); else hist.append(m);
    renderChannel(channelKey);
    scheduleHistorySave();
}

void MainWindow::showLate(const QString &channelKey, const Msg &m)
{
    if (!m_logs.contains(channelKey)) return;
    QList<Msg> &hist = m_history[channelKey];
    // The "missing" line only marked where the hole was noticed; the line
    // itself goes where it was said (see ChatOrder.h).
    const int ph = findSeq(channelKey, m.origin, m.day, m.seq, true);
    if (ph >= 0) hist.removeAt(ph);
    hist.insert(lateInsertIndex(hist, m), m);
    renderChannel(channelKey);
    scheduleHistorySave();
}

void MainWindow::showLost(const QString &channelKey, const QString &origin, const QString &day, int seq)
{
    const int ph = findSeq(channelKey, origin, day, seq, true);
    if (ph < 0) return;
    Msg &m = m_history[channelKey][ph];
    m.state = MsgLost;
    m.text = QString("✗ message #%1 from %2 not received").arg(seq).arg(origin);
    renderChannel(channelKey);
    scheduleHistorySave();
}

void MainWindow::showQrt(const QString &from, const QStringList &channels)
{
    // Every room where that station spoke, as far as we know (this session,
    // or the saved history).
    QStringList where = channels;
    for (auto it = m_history.constBegin(); it != m_history.constEnd(); ++it) {
        if (where.contains(it.key())) continue;
        for (const Msg &m : it.value())
            if (!m.system && m.who == from) { where << it.key(); break; }
    }
    const QDateTime now = QDateTime::currentDateTime();
    for (const QString &ch : where)
        if (m_logs.contains(ch)) appendSystem(ch, QString("%1 QRT %2").arg(from, now.toString("HH:mm")));
    auto st = m_stations.find(from);
    if (st != m_stations.end()) {
        st->qrt = true;
        st->qrtAt = now;
        refreshRoster();
        pushNetMap();   // even with the map CLOSED: the hidden window records
                        // trails (walk 2026-12-13 was lost to the old gate)
    }
}

// The status line tells the operator what the frequency is doing, the way
// they would hear it on voice: busy, how many of their lines are waiting.
void MainWindow::updatePaceHint()
{
    if (m_remote)
        m_remote->broadcast("busy", QJsonObject{
            { "state", m_paceState }, { "waiting", m_waiting } });
    if (m_signedOff) return;
    if (m_waiting > 0) {
        setStatus(QString("⏳ Frequency %1 — %2 line%3 waiting, sent when it clears (Esc takes the last back)")
                      .arg(m_paceState == "congested" ? "congested"
                           : m_paceState == "busy" ? "busy" : "in use")
                      .arg(m_waiting).arg(m_waiting > 1 ? "s" : ""), Mesh25Theme::accent());
        m_paceHinted = true;
    } else if (m_paceState != "normal") {
        setStatus(QString("Frequency %1 — your next line may wait a moment").arg(m_paceState), Mesh25Theme::accent());
        m_paceHinted = true;
    } else if (m_paceHinted) {
        setStatus("Frequency clear", "#5ab887");
        m_paceHinted = false;
    }
}

bool MainWindow::cancelLastWaiting()
{
    const QList<Msg> &hist = m_history.value(activeChannelKey());
    for (int i = hist.size() - 1; i >= 0; --i)
        if (hist[i].state == MsgWaiting && !hist[i].qid.isEmpty()) {
            sendCmd(QJsonObject{ {"type", "cancel-queued"}, {"qid", hist[i].qid} });
            return true;
        }
    return false;
}

// Sign-off: the QRT frames are queued; close once they have left for the TNC
// (bounded, so a stuck link never keeps the window open).
void MainWindow::finishSignOff()
{
    if (!m_signedOff) return;
    if (m_tnc && m_tnc->pendingBytes() > 0 && ++m_flushTries < 20) {
        QTimer::singleShot(100, this, [this]{ finishSignOff(); });
        return;
    }
    close();
}

// ---- sending --------------------------------------------------------------

bool MainWindow::isRoomTab(const QString &key) const
{
    const QString k = key.toUpper();
    return k == "CQ" || m_defaultCodes.contains(key) || m_defaultCodes.contains(k)
           || m_joinedRooms.contains(k);
}

QString MainWindow::bestPath(const QString &call) const
{
    if (directConfirmed(call)) return QString();                  // it hears us: direct
    if (m_tabRelay.contains(call)) return m_tabRelay.value(call); // the relay this talk uses
    if (m_engine) {                                               // a learned one-relay route
        bool ok = false, conf = false;
        const QStringList via = m_engine->routeTo(call, &ok, &conf);
        if (ok && via.size() == 1) return via.first();
    }
    // A station whose beacon lists it (the roster parent), most recently heard.
    QString best; QDateTime bestAt;
    for (auto it = m_stations.constBegin(); it != m_stations.constEnd(); ++it)
        if (it.value().neighbors.contains(call) && (best.isEmpty() || it.value().lastHeard > bestAt)) {
            best = it.key(); bestAt = it.value().lastHeard;
        }
    if (!best.isEmpty() && !m_stations.contains(call)) return best;
    if (m_stations.contains(call)) return QString();              // heard, no relay known: try direct
    return QStringLiteral("*mesh");                               // nothing known: flood
}

void MainWindow::sendDmText(const QString &to, const QString &text)
{
    const QString path = bestPath(to);
    if (path == "*mesh") {                // nobody knows the way: the mesh carries it
        QJsonObject cmd;
        cmd.insert("type", "mesh");
        cmd.insert("dest", to);
        cmd.insert("text", text);
        engineCommand(cmd);
        ensureTab(to, to, /*closable=*/true);
        appendMessage(to, m_me.isEmpty() ? "me" : m_me, text,
                      QDateTime::currentDateTime().toString("HH:mm:ss") + " · via mesh", /*mine=*/true);
        return;
    }
    setTabRelay(to, path);                // announces a change of way
    QJsonObject cmd;
    cmd.insert("type", "tx");
    cmd.insert("to", to);
    cmd.insert("text", text);
    cmd.insert("via", path);
    engineCommand(cmd);
}

QStringList MainWindow::knownStations() const
{
    QSet<QString> s;
    for (auto it = m_stations.constBegin(); it != m_stations.constEnd(); ++it) {
        s.insert(it.key());
        for (const QString &n : it.value().neighbors) s.insert(n);
    }
    s.remove(m_me);
    QStringList l = s.values();
    std::sort(l.begin(), l.end());
    return l;
}

void MainWindow::sendDmVia(const QString &target, const QString &via, const QString &text)
{
    if (target.isEmpty() || text.isEmpty()) return;
    ensureTab(target, target, /*closable=*/true);
    setTabRelay(target, via);
    QJsonObject cmd;
    cmd.insert("type", "tx");
    cmd.insert("to", target);
    cmd.insert("text", text);
    cmd.insert("via", via);
    engineCommand(cmd);
    setStatus(QString("To %1 via %2…").arg(target, via), "#6cb6ff");
}

void MainWindow::setDmStatus(const QString &channel, const QString &day, int seq, const QString &status)
{
    static const QStringList marks = { " · ⏳", " · ↪", " · ✓", " · ↻", " · ✗" };
    for (auto it = m_history.begin(); it != m_history.end(); ++it) {
        if (it.key().compare(channel, Qt::CaseInsensitive) != 0) continue;
        for (Msg &m : it.value()) {
            if (!m.mine || m.seq != seq || (!day.isEmpty() && !m.day.isEmpty() && m.day != day)) continue;
            int cut = -1;
            for (const QString &k : marks) { const int i = m.meta.indexOf(k); if (i >= 0 && (cut < 0 || i < cut)) cut = i; }
            if (cut >= 0) m.meta.truncate(cut);
            m.meta += " · " + status;
            renderChannel(it.key());
            if (m_remote)
                m_remote->broadcast("msg", QJsonObject{
                    { "chan", it.key() }, { "day", m.day }, { "seq", seq },
                    { "status", status } });
            return;
        }
    }
}

bool MainWindow::directConfirmed(const QString &call) const
{
    if (!m_engine || call.isEmpty()) return false;
    bool ok = false, conf = false;
    const QStringList via = m_engine->routeTo(call, &ok, &conf);
    return ok && conf && via.isEmpty();
}

// We hear this station directly (a direct link exists — confirmed OR assumed).
// Weaker than directConfirmed: enough to prefer a direct reply over a relay,
// so a cluster bridging the station can't hijack the reply path into the mesh.
bool MainWindow::directReachable(const QString &call) const
{
    if (!m_engine || call.isEmpty()) return false;
    bool ok = false, conf = false;
    const QStringList via = m_engine->routeTo(call, &ok, &conf);
    return ok && via.isEmpty();
}

void MainWindow::setTabRelay(const QString &call, const QString &via)
{
    if (call.isEmpty()) return;
    const QString was = m_tabRelay.value(call);
    if (via.isEmpty()) {
        if (m_tabRelay.remove(call))
            appendSystem(call, QString("%1 is confirmed hearing this station — replies now go direct.").arg(call));
        m_oneWayNoted.remove(call);
        return;
    }
    m_tabRelay.insert(call, via);
    if (was != via)
        appendSystem(call, QString("Replies to %1 go via %2 (reached through it).").arg(call, via));
}

void MainWindow::sendCurrent()
{
    const QString text = m_input->text().trimmed();
    if (text.isEmpty())
        return;
    const QString to = activeChannelKey();
    if (to.isEmpty())
        return;
    // SMA#67 (also SMA-67, SMA 67), SMA#60-67, SMA#67 VA2GWM: send that line
    // to this room again - ours, or the copy we hold of another station's.
    // The "say again" of chat; it is not sent as a chat line.
    static const QRegularExpression sma(
        QStringLiteral("^SMA\\s*[-#]?\\s*(\\d{1,5})(?:\\s*-\\s*(\\d{1,5}))?"
                       "(?:\\s+([A-Z0-9]{3,7}(?:-\\d{1,2})?))?$"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch mm = sma.match(text);
    if (mm.hasMatch()) {
        QJsonObject rs;
        rs.insert("type", "resend");
        rs.insert("room", to);
        rs.insert("from", mm.captured(1).toInt());
        rs.insert("to", mm.captured(2).isEmpty() ? mm.captured(1).toInt() : mm.captured(2).toInt());
        if (!mm.captured(3).isEmpty()) rs.insert("origin", mm.captured(3).toUpper());
        engineCommand(rs);
        m_input->clear();
        return;
    }
    // APRS tab: the first word is the HT the message goes to (APRS has an
    // addressee INSIDE the message, no rooms) — "VA2GWM-1 meet at the CP".
    if (to == QLatin1String("APRS")) {
        const int sp = text.indexOf(' ');
        const QString dest = sp > 0 ? text.left(sp).toUpper() : QString();
        static const QRegularExpression callRx(
            QStringLiteral("^[A-Z0-9]{3,7}(-\\d{1,2})?$"));
        if (sp <= 0 || !callRx.match(dest).hasMatch()) {
            appendSystem("APRS", "To message an APRS station, start the line "
                                 "with its callsign:  VA2GWM-1 your text");
            return;
        }
        const QString body = text.mid(sp + 1).trimmed();
        // The APRS spec caps a message at 67 characters. Refuse loudly —
        // a silent cut would hand the HT half a sentence.
        if (body.size() > 67) {
            appendSystem("APRS", QString("APRS messages carry at most 67 "
                "characters — this one is %1. Shorten it and send again.")
                .arg(body.size()));
            return;
        }
        engineCommand(QJsonObject{ {"type", "aprs-msg"}, {"to", dest},
                                   {"text", body} });
        m_input->clear();
        return;
    }
    if (m_tabRelay.contains(to) && directConfirmed(to))
        setTabRelay(to, QString());           // it hears us now: go direct
    if (isRoomTab(to)) {
        QJsonObject cmd;
        cmd.insert("type", "tx");
        cmd.insert("to", to);
        cmd.insert("text", text);
        engineCommand(cmd);
    } else {
        sendDmText(to, text);                 // direct, via a relay, or mesh: chosen now
    }
    QStringList &h = m_sentHistory[to];
    if (h.isEmpty() || h.last() != text) h.append(text);
    while (h.size() > 50) h.removeFirst();
    m_recallPos = -1;
    m_recallDraft.clear();
    m_input->clear();
}

// Step through this room's sent messages: -1 = older (Up), +1 = newer (Down).
// The first Up keeps whatever was being typed, so Down past the newest entry
// gives it back — the same feel as a shell prompt.
void MainWindow::recall(int step)
{
    const QStringList h = m_sentHistory.value(activeChannelKey());
    if (h.isEmpty()) return;
    if (m_recallPos < 0) {
        if (step > 0) return;                 // nothing newer than the draft
        m_recallDraft = m_input->text();
        m_recallPos = h.size();
    }
    const int pos = m_recallPos + step;
    if (pos < 0) return;                      // already at the oldest
    if (pos >= h.size()) {                    // walked past the newest
        m_recallPos = -1;
        m_input->setText(m_recallDraft);
        return;
    }
    m_recallPos = pos;
    m_input->setText(h.at(pos));
    m_input->end(false);                      // cursor at the end, ready to edit
}

bool MainWindow::eventFilter(QObject *obj, QEvent *ev)
{
    if (ev->type() != QEvent::KeyPress)
        return QMainWindow::eventFilter(obj, ev);
    auto *ke = static_cast<QKeyEvent *>(ev);

    // Up/Down inside the message field: recall sent messages for this room.
    if (obj == m_input) {
        if (ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))
            return false;
        if (ke->key() == Qt::Key_Up)   { recall(-1); return true; }
        if (ke->key() == Qt::Key_Down) { recall(+1); return true; }
        if (ke->key() == Qt::Key_Escape && m_input->text().isEmpty() && cancelLastWaiting())
            return true;
        return false;
    }

    // Type-anywhere: a plain letter pressed anywhere in THIS window, while the
    // focus is not already in something editable, goes to the message field.
    auto *w = qobject_cast<QWidget *>(obj);
    if (!w || w->window() != this || !m_input || !m_input->isEnabled())
        return false;
    if (ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))
        return false;                         // shortcuts stay shortcuts
    const QString t = ke->text();
    if (t.size() != 1 || !t.at(0).isLetter())
        return false;
    QWidget *f = QApplication::focusWidget();
    if (f == m_input) return false;
    if (qobject_cast<QLineEdit *>(f) || qobject_cast<QAbstractSpinBox *>(f))
        return false;                         // another field is taking input
    if (auto *te = qobject_cast<QTextEdit *>(f); te && !te->isReadOnly())
        return false;
    if (auto *pe = qobject_cast<QPlainTextEdit *>(f); pe && !pe->isReadOnly())
        return false;
    if (auto *cb = qobject_cast<QComboBox *>(f); cb && cb->isEditable())
        return false;
    m_input->setFocus(Qt::OtherFocusReason);
    m_input->insert(t);
    return true;
}

void MainWindow::joinRoom(const QString &code)
{
    m_joinedRooms.insert(code.toUpper());
    QJsonObject cmd;
    cmd.insert("type", "join");
    cmd.insert("room", code);
    engineCommand(cmd);
    ensureTab(code, roomDisplay(code), /*closable=*/ !m_defaultCodes.contains(code));
    if (m_logs.contains(code))
        m_tabs->setCurrentWidget(m_logs.value(code));
}

void MainWindow::promptJoinRoom()
{
    bool ok = false;
    QString name = QInputDialog::getText(this, "Join room",
        "Room name (1-6 letters/digits, e.g. NET1):",
        QLineEdit::Normal, "", &ok).trimmed().toUpper();
    if (!ok || name.isEmpty())
        return;
    static const QRegularExpression re("^[A-Z0-9]{1,6}$");
    if (!re.match(name).hasMatch()) {
        appendSystem(activeChannelKey(),
                     QString("Invalid room '%1' — 1-6 letters/digits only (AX.25 limit).").arg(name));
        return;
    }
    if (!m_roomLabels.contains(name))
        m_roomLabels.insert(name, name);
    joinRoom(name);
}

void MainWindow::promptNewDm()
{
    bool ok = false;
    QString call = QInputDialog::getText(this, "Message a station",
        "Station callsign (e.g. VA2GWM or VA2GWM-7):",
        QLineEdit::Normal, "", &ok).trimmed().toUpper();
    if (!ok || call.isEmpty())
        return;
    static const QRegularExpression re("^[A-Z0-9]{1,6}(-([0-9]|1[0-5]))?$");
    if (!re.match(call).hasMatch()) {
        appendSystem(activeChannelKey(),
                     QString("Invalid callsign '%1' — e.g. VA2GWM or VA2GWM-7.").arg(call));
        return;
    }
    openDmTo(call);
}

void MainWindow::openDmTo(const QString &callsign)
{
    if (callsign.isEmpty()) return;
    ensureTab(callsign, callsign, /*closable=*/true);
    const QString path = bestPath(callsign);
    if (path == "*mesh")
        appendSystem(callsign, QString("No known way to %1 yet: messages go out via the mesh "
                                       "(relayed by everyone) until one is learned.").arg(callsign));
    else
        setTabRelay(callsign, path);      // says "replies go via X" when it is a relay
    if (m_logs.contains(callsign))
        m_tabs->setCurrentWidget(m_logs.value(callsign));
    m_input->setFocus();
}

// ---- beacons / Stations-on-Air roster -------------------------------------

void MainWindow::startBeaconIfEnabled()
{
#ifdef MESH25_NOBEACONS
    // ./build.sh --drill --nobeacons: NO automatic beacons, whatever the Beacon
    // menu says - for recorded drills, where every beacon must come from a cue
    // or Ctrl+B so a station never shows up on a map before its moment.
    return;
#endif
#ifdef MESH25_DRILL
    // Drill build: the Beacon menu applies (beacons are part of bench tests),
    // except while a stress test runs (they would skew the measurement).
    if (drillActive()) return;
#endif
    if (!m_beaconEnabled || !m_ready || !m_engine) {
        if (m_smartBeacon) m_smartBeacon->stop();
        return;
    }
    if (m_beaconSmart) {
        // Smart move beaconing: the GUI owns the schedule (the GPS lives
        // here) — keep the engine's own periodic timer OFF and run the 5 s
        // move/park checker instead. First beacon announces right away.
        QJsonObject stop; stop.insert("type", "beacon"); stop.insert("action", "stop");
        engineCommand(stop);
        if (!m_smartBeacon) {
            m_smartBeacon = new QTimer(this);
            m_smartBeacon->setInterval(5000);
            connect(m_smartBeacon, &QTimer::timeout, this, &MainWindow::smartBeaconTick);
        }
        m_smartBeacon->start();
        if (!m_lastBeaconMs) beaconNow();
        m_beaconUsedGps = gpsFixFresh();
        return;
    }
    if (m_smartBeacon) m_smartBeacon->stop();
    QJsonObject cmd;
    cmd.insert("type", "beacon");
    cmd.insert("action", "start");
    cmd.insert("intervalMin", m_beaconInterval);
    cmd.insert("text", m_beaconText);
    cmd.insert("grid", myGrid());
    {
        double pla = 0, plo = 0;
        cmd.insert("pos", myPreciseLatLon(pla, plo) ? Geo::posString(pla, plo) : QString());
    }
    cmd.insert("gpsTime", gpsFixFresh());   // Slice 7: GPS → aligned-slot beacons
    engineCommand(cmd);
    m_beaconUsedGps = gpsFixFresh();
}

// The smart-beacon clock, every 5 s while enabled:
//   MOVING — moved >= m_beaconMoveM metres since the last beacon AND at least
//            m_beaconMinS seconds have passed (the floor that stops a 100 m
//            rule from beaconing every 3.6 s at highway speed) → beacon.
//   PARKED — no (usable) movement: the classic interval decides, same as the
//            engine's own timer would.
void MainWindow::smartBeaconTick()
{
    if (!m_beaconEnabled || !m_beaconSmart || !m_ready || !m_engine) return;
    if (drillActive()) return;
#ifdef MESH25_NOBEACONS
    return;
#endif
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!m_lastBeaconMs) { beaconNow(); return; }
    const qint64 since = now - m_lastBeaconMs;
    bool due = since >= (qint64) m_beaconInterval * 60000;       // parked fallback
    if (!due && since >= (qint64) m_beaconMinS * 1000) {
        double la = 0, lo = 0;
        if (myPreciseLatLon(la, lo)) {
            if (!m_lastBeaconPosOk) {
                due = true;                   // first fix after a blind beacon
            } else {
                const double movedM =
                    Geo::distanceKm(m_lastBeaconLat, m_lastBeaconLon, la, lo) * 1000.0;
                due = movedM >= (double) m_beaconMoveM;
            }
        }
    }
    if (due) beaconNow();
}

bool MainWindow::drillActive() const
{
#ifdef MESH25_DRILL
    return m_stressFile || m_stressArmed;     // only a stress test pauses beacons
#else
    return false;
#endif
}

void MainWindow::toggleBeacon(bool on)
{
    m_beaconEnabled = on;
    saveSettings();
    if (on) {
        startBeaconIfEnabled();
        setStatus(m_beaconSmart
            ? QString("Beaconing: every %1 m on the move (min %2 s), every %3 min parked")
                  .arg(m_beaconMoveM).arg(m_beaconMinS).arg(m_beaconInterval)
            : QString("Beaconing every %1 min: \"%2\"").arg(m_beaconInterval).arg(m_beaconText),
            Mesh25Theme::accent());
    } else {
        if (m_smartBeacon) m_smartBeacon->stop();
        if (m_engine) {
            QJsonObject cmd; cmd.insert("type", "beacon"); cmd.insert("action", "stop");
            engineCommand(cmd);
        }
        setStatus("Beacon off", "#888");
    }
}

// ONE place for everything beacon: text, parked interval, startup, and the
// smart move rules. (Replaced the four separate menu entries.)
void MainWindow::openBeaconDialog()
{
    QDialog dlg(this);
    dlg.setWindowTitle("Mesh25 — Beacon settings");
    dlg.setStyleSheet(companionStyle());
    QVBoxLayout *lay = new QVBoxLayout(&dlg);

    QCheckBox *on = new QCheckBox("Enable beacon", &dlg);
    on->setChecked(m_beaconEnabled);
    lay->addWidget(on);

    QFormLayout *form = new QFormLayout();
    QLineEdit *text = new QLineEdit(m_beaconText, &dlg);
    text->setPlaceholderText("short presence text — QRV, QTH, freq…");
    form->addRow("Beacon text:", text);
    QSpinBox *interval = new QSpinBox(&dlg);
    interval->setRange(5, 60);
    interval->setValue(m_beaconInterval);
    interval->setSuffix(" min");
    interval->setToolTip("Time between beacons when parked (and the only clock "
                         "when smart move beaconing is off).");
    form->addRow("Interval (parked):", interval);
    lay->addLayout(form);

    QCheckBox *atStart = new QCheckBox("Send one beacon on startup", &dlg);
    atStart->setChecked(m_beaconAtStart);
    lay->addWidget(atStart);

    QCheckBox *smart = new QCheckBox("Smart move beaconing (needs GPS)", &dlg);
    smart->setChecked(m_beaconSmart);
    smart->setToolTip("Beacon by DISTANCE while moving, by TIME while parked.");
    lay->addWidget(smart);

    QFormLayout *sform = new QFormLayout();
    QSpinBox *moveM = new QSpinBox(&dlg);
    moveM->setRange(25, 5000);
    moveM->setValue(m_beaconMoveM);
    moveM->setSuffix(" m");
    sform->addRow("Beacon after moving:", moveM);
    QSpinBox *minS = new QSpinBox(&dlg);
    minS->setRange(10, 600);
    minS->setValue(m_beaconMinS);
    minS->setSuffix(" s");
    minS->setToolTip("The floor between move-beacons: at highway speed a 100 m "
                     "rule alone would transmit every few seconds.");
    sform->addRow("…but never more often than:", minS);
    lay->addLayout(sform);

    QLabel *hint = new QLabel(&dlg);
    hint->setWordWrap(true);
    auto updateHint = [hint, moveM, minS, interval, smart] {
        hint->setText(smart->isChecked()
            ? QString("<i>Moving: a beacon every %1 m, at most one per %2 s. "
                      "Parked: one every %3 min.</i>")
                  .arg(moveM->value()).arg(minS->value()).arg(interval->value())
            : QString("<i>One beacon every %1 min, moving or not.</i>")
                  .arg(interval->value()));
    };
    updateHint();
    connect(smart, &QCheckBox::toggled, &dlg, updateHint);
    connect(moveM, QOverload<int>::of(&QSpinBox::valueChanged), &dlg, updateHint);
    connect(minS,  QOverload<int>::of(&QSpinBox::valueChanged), &dlg, updateHint);
    connect(interval, QOverload<int>::of(&QSpinBox::valueChanged), &dlg, updateHint);
    lay->addWidget(hint);

    QDialogButtonBox *bb = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(bb);

    if (dlg.exec() != QDialog::Accepted) return;

    m_beaconText     = text->text().trimmed().isEmpty() ? "QRV" : text->text().trimmed();
    m_beaconInterval = interval->value();
    m_beaconAtStart  = atStart->isChecked();
    m_beaconSmart    = smart->isChecked();
    m_beaconMoveM    = moveM->value();
    m_beaconMinS     = minS->value();
    saveSettings();
    if (m_beaconToggleAction && m_beaconToggleAction->isChecked() != on->isChecked()) {
        m_beaconToggleAction->setChecked(on->isChecked());   // triggers toggleBeacon()
    } else if (m_beaconEnabled) {
        startBeaconIfEnabled();          // re-arm with the new text/intervals/mode
        setStatus(m_beaconSmart
            ? QString("Beaconing: every %1 m on the move (min %2 s), every %3 min parked")
                  .arg(m_beaconMoveM).arg(m_beaconMinS).arg(m_beaconInterval)
            : QString("Beaconing every %1 min: \"%2\"").arg(m_beaconInterval).arg(m_beaconText),
            Mesh25Theme::accent());
    }
}

void MainWindow::beaconNow()
{
    if (!m_ready || !m_engine) {
        setStatus("Not on air yet — can't beacon", "#cc8844");
        return;
    }
    QJsonObject cmd;
    cmd.insert("type", "beacon");
    cmd.insert("action", "once");      // bridge sends a single beacon immediately
    cmd.insert("text", m_beaconText);
    cmd.insert("grid", myGrid());
    {
        double pla = 0, plo = 0;
        cmd.insert("pos", myPreciseLatLon(pla, plo) ? Geo::posString(pla, plo) : QString());
    }
    engineCommand(cmd);
    setStatus(QString("Beacon sent: \"%1\"").arg(m_beaconText), Mesh25Theme::accent());
    // Smart beaconing measures movement FROM the last beacon, whoever sent it
    // (button, remote head, or the smart clock itself).
    m_lastBeaconMs = QDateTime::currentMSecsSinceEpoch();
    double bla = 0, blo = 0;
    m_lastBeaconPosOk = myPreciseLatLon(bla, blo);
    if (m_lastBeaconPosOk) { m_lastBeaconLat = bla; m_lastBeaconLon = blo; }
}


void MainWindow::requestParkedMail()
{
    if (!m_ready || !m_engine) { setStatus("Not on air yet", "#cc8844"); return; }
    // Broadcast — "anyone holding mail for me, send it." No need to know which
    // station; any host that's holding mail for us will answer.
    QJsonObject cmd;
    cmd.insert("type", "park-request");   // no host = broadcast to MBOX
    engineCommand(cmd);
    setStatus("↗ Asked any station holding mail for you to send it…", "#6cb6ff");
}

void MainWindow::toggleParkHost(bool on)
{
    m_parkHostEnabled = on;
    saveSettings();
    if (m_engine && m_ready) {
        QJsonObject cmd;
        cmd.insert("type", "parking");
        cmd.insert("enabled", on);
        engineCommand(cmd);
    }
    setStatus(on ? "🏦 Now acting as a mailbox station for other stations"
                 : "Mailbox station mode off", on ? Mesh25Theme::accent() : "#888");
}

void MainWindow::openParkBox()
{
    // The mail we're holding for others is just another mailbox folder now.
    MailWindow *m = mailbox();
    m->showParkFolder();
    m->show(); m->raise(); m->activateWindow();
    QJsonObject q; q.insert("type", "park-list"); engineCommand(q);   // fetch current held mail
}

void MainWindow::openKeys()
{
    if (!m_keysWin) {
        m_keysWin = new QDialog(nullptr);
        m_keysWin->setWindowFlags(Qt::Window);
        m_keysWin->setWindowTitle("Mesh25 — Key Management");
        m_keysWin->setAttribute(Qt::WA_QuitOnClose, false);
        m_keysWin->resize(580, 430);

        QVBoxLayout *lay = new QVBoxLayout(m_keysWin);
        QHBoxLayout *meRow = new QHBoxLayout();
        m_keysMe = new QLabel("My identity: —", m_keysWin);
        m_keysMe->setWordWrap(true);
        m_keysMe->setStyleSheet("font-weight:bold;");
        QPushButton *genBtn = new QPushButton("🆕 Generate my key", m_keysWin);
        genBtn->setToolTip("Create your Ed25519 signing identity (or make a fresh one)");
        QPushButton *expBtn = new QPushButton("⬆ Export…", m_keysWin);
        expBtn->setToolTip("Save your identity to a file (to copy to another of YOUR stations, e.g. a -2)");
        QPushButton *impBtn = new QPushButton("⬇ Import…", m_keysWin);
        impBtn->setToolTip("Adopt an identity file from another of your stations (replaces this one's)");
        meRow->addWidget(m_keysMe, 1);
        meRow->addWidget(genBtn);
        meRow->addWidget(expBtn);
        meRow->addWidget(impBtn);
        lay->addLayout(meRow);
        connect(genBtn, &QPushButton::clicked, this, [this]() {
            const auto r = QMessageBox::question(m_keysWin, "Generate signing key",
                "Create a new signing identity for your callsign?\n\n"
                "If you already had one, other stations will need to re-learn your new "
                "key (they'll get a 'key changed' prompt). Continue?",
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (r != QMessageBox::Yes) return;
            QJsonObject c; c.insert("type", "key-generate"); engineCommand(c);
        });
        // Export: write this station's keystore to a file (USB) to clone to another
        // station of the same operator (same base callsign → must share the key).
        connect(expBtn, &QPushButton::clicked, this, [this]() {
            const QString def = QDir::homePath() + "/mesh25-identity-" + m_me + ".txt";
            const QString path = QFileDialog::getSaveFileName(m_keysWin,
                "Export Mesh25 identity", def, "Mesh25 keystore (*.txt)");
            if (path.isEmpty()) return;
            QJsonObject c; c.insert("type", "identity-export"); c.insert("path", path); engineCommand(c);
        });
        // Import: adopt an identity file (REPLACES this station's identity + peer keys).
        connect(impBtn, &QPushButton::clicked, this, [this]() {
            const auto r = QMessageBox::warning(m_keysWin, "Import identity",
                "Replace THIS station's identity with the one in the file?\n\n"
                "Use this only to share one operator's key across their own stations "
                "(e.g. copy VA2OPS-1's key to VA2OPS-2). It overwrites the current key "
                "and learned station keys here.",
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (r != QMessageBox::Yes) return;
            const QString path = QFileDialog::getOpenFileName(m_keysWin,
                "Import Mesh25 identity", QDir::homePath(), "Mesh25 keystore (*.txt);;All files (*)");
            if (path.isEmpty()) return;
            QJsonObject c; c.insert("type", "identity-import"); c.insert("path", path); engineCommand(c);
        });
        QLabel *hint = new QLabel("Station keys are learned automatically on first contact. "
                                  "Confirm a fingerprint over voice, then mark it verified.", m_keysWin);
        hint->setWordWrap(true); hint->setStyleSheet("color:#888;");
        lay->addWidget(hint);

        m_keysTable = new QTableWidget(0, 3, m_keysWin);
        m_keysTable->setHorizontalHeaderLabels({"Station", "Fingerprint", "Trust"});
        m_keysTable->horizontalHeader()->setStretchLastSection(true);
        m_keysTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
        m_keysTable->setSelectionBehavior(QAbstractItemView::SelectRows);
        m_keysTable->setSelectionMode(QAbstractItemView::SingleSelection);
        m_keysTable->verticalHeader()->setVisible(false);
        lay->addWidget(m_keysTable, 1);

        QHBoxLayout *bar = new QHBoxLayout();
        QPushButton *getAll  = new QPushButton("📡 Get keys from net", m_keysWin);
        getAll->setToolTip("Ask every station on the channel to send its public key");
        QPushButton *verify  = new QPushButton("🔐 Mark verified", m_keysWin);
        QPushButton *refetch = new QPushButton("🔁 Re-fetch", m_keysWin);
        QPushButton *forget  = new QPushButton("Forget", m_keysWin);
        QPushButton *refresh = new QPushButton("Refresh", m_keysWin);
        QPushButton *closeBtn = new QPushButton("Close", m_keysWin);
        bar->addWidget(getAll); bar->addWidget(verify); bar->addWidget(refetch); bar->addWidget(forget);
        bar->addStretch(1); bar->addWidget(refresh); bar->addWidget(closeBtn);
        lay->addLayout(bar);
        connect(getAll, &QPushButton::clicked, this, [this]() {
            QJsonObject c; c.insert("type", "key-request-all"); engineCommand(c);
            setStatus("📡 Asked every station for its key…", "#6cb6ff");
        });

        auto selCall = [this]() -> QString {
            const int r = m_keysTable->currentRow();
            return (r >= 0 && m_keysTable->item(r, 0)) ? m_keysTable->item(r, 0)->text() : QString();
        };
        auto cmdFor = [this](const QString &type, const QString &call) {
            if (call.isEmpty()) { setStatus("Select a station first", "#cc8844"); return; }
            QJsonObject c; c.insert("type", type); c.insert("call", call); engineCommand(c);
            QJsonObject q; q.insert("type", "keys-list"); engineCommand(q);   // refresh
        };
        connect(verify,  &QPushButton::clicked, this, [=]() { cmdFor("key-verify",  selCall()); });
        connect(refetch, &QPushButton::clicked, this, [=]() { cmdFor("key-request", selCall()); });
        connect(forget,  &QPushButton::clicked, this, [=]() { cmdFor("key-forget",  selCall()); });
        connect(refresh, &QPushButton::clicked, this, [this]() {
            QJsonObject q; q.insert("type", "keys-list"); engineCommand(q); });
        connect(closeBtn, &QPushButton::clicked, m_keysWin, &QDialog::close);
        m_keysWin->setStyleSheet(companionStyle());
    }
    QJsonObject q; q.insert("type", "keys-list"); engineCommand(q);
    m_keysWin->show(); m_keysWin->raise(); m_keysWin->activateWindow();
}

void MainWindow::populateKeys(const QJsonObject &o)
{
    if (m_keysMe)
        m_keysMe->setText(QString("My identity:  %1   ·   fingerprint %2   ·   %3")
            .arg(o.value("mycall").toString(),
                 o.value("myfp").toString(),
                 o.value("signing").toBool() ? "signing ON" : "unsigned"));
    if (!m_keysTable) return;
    const QJsonArray items = o.value("items").toArray();
    m_keysTable->setRowCount(items.size());
    int r = 0;
    for (const QJsonValue &v : items) {
        const QJsonObject k = v.toObject();
        const bool ver = k.value("verified").toBool();
        const bool me  = k.value("me").toBool();
        m_keysTable->setItem(r, 0, new QTableWidgetItem(me ? k.value("call").toString() + "  (you)"
                                                           : k.value("call").toString()));
        m_keysTable->setItem(r, 1, new QTableWidgetItem(k.value("fingerprint").toString()));
        QTableWidgetItem *t = new QTableWidgetItem(me ? "🔑 my key"
                                                      : ver ? "🔐 verified" : "✓ seen (unverified)");
        t->setForeground(QColor(me ? "#6cb6ff" : ver ? Mesh25Theme::accent() : "#e0a33a"));
        m_keysTable->setItem(r, 2, t);
        ++r;
    }
    if (m_keysWin)
        m_keysWin->setWindowTitle(items.isEmpty()
            ? "Mesh25 — Key Management (no station keys yet)"
            : QString("Mesh25 — Key Management (%1 station key(s))").arg(items.size()));
}

void MainWindow::onRosterActivated()
{
    QTreeWidgetItem *it = m_roster->currentItem();
    if (!it) return;
    const QString call = it->data(0, Qt::UserRole).toString();
    if (call.isEmpty()) return;
    const QString kind = it->data(0, Qt::UserRole + 1).toString();

    // A direct station, or a relay-child we can also hear directly → DM it.
    if (kind == "direct" || m_stations.contains(call)) {
        openDmTo(call);
        return;
    }
    // A relay-only station → its room; the path (via its relay) is chosen for us.
    openDmTo(call);
}

QString MainWindow::knownGrid(const QString &call) const
{
    // The engine's grid table is the authority: it keeps the best position it
    // has seen (precise "lat;lon" from a beacon's field 5 beats the coarse
    // grid, first-hand beats second-hand). The station's own grid field is
    // the fallback for anything learned before the engine reported.
    const QString rep = m_reportedGrid.value(call.toUpper());
    if (!rep.isEmpty()) return rep;
    return m_stations.value(call).grid;
}

void MainWindow::upsertStation(const QString &callsign, const QString &comment,
                               const QString &grid, const QStringList &neighbors)
{
    Station &st = m_stations[callsign];
    st.comment = comment;
    if (!grid.isEmpty()) st.grid = grid;
    if (!neighbors.isEmpty()) st.neighbors = neighbors;
    st.lastHeard = QDateTime::currentDateTime();
    st.qrt = false;
    refreshRoster();
}

void MainWindow::markHeard(const QString &call)
{
    // Any direct contact (chat, DM, mail, a relay we heard) proves the station
    // is on air and reachable — put it on the roster/map even if it never
    // beacons. Grid/comment/neighbours stay whatever a beacon last provided
    // (empty until then → shown with no distance, placed in the map's fallback).
    if (call.isEmpty() || call == m_me)
        return;
    Station &st = m_stations[call];   // creates with empty fields if new
    st.lastHeard = QDateTime::currentDateTime();
    st.qrt = false;
    refreshRoster();
    if ((m_netmap && m_netmap->isVisible()) || (m_mapWin && m_mapWin->isVisible()))
        pushNetMap();
}

void MainWindow::ageRoster()
{
    refreshRoster();     // also drops stale stations (see below)
    updateGpsLabel();    // refresh the GPS live/manual indicator + staleness
}

void MainWindow::refreshRoster()
{
    const QDateTime now = QDateTime::currentDateTime();
    // Expire stations not heard in 60 min.
    for (auto it = m_stations.begin(); it != m_stations.end(); ) {
        if (it.value().lastHeard.secsTo(now) > 60 * 60) it = m_stations.erase(it);
        else ++it;
    }
    m_roster->clear();
    // Most-recently-heard first.
    QList<QString> calls = m_stations.keys();
    std::sort(calls.begin(), calls.end(), [&](const QString &a, const QString &b){
        return m_stations[a].lastHeard > m_stations[b].lastHeard;
    });
    double myLa = 0, myLo = 0;
    const bool haveMine = myLatLon(myLa, myLo);

    for (const QString &call : calls) {
        const Station &st = m_stations[call];
        const QString kg = knownGrid(call);
        const qint64 secs = st.lastHeard.secsTo(now);
        QString age = secs < 60 ? "now"
                    : secs < 3600 ? QString("%1m").arg(secs / 60)
                    : QString("%1h").arg(secs / 3600);
        QString dist;
        double la, lo;
        const bool havePos = Geo::posToLatLon(kg, la, lo);
        if (haveMine && havePos) {
            const int km = (int) std::lround(Geo::distanceKm(myLa, myLo, la, lo));
            dist = QString(" · %1 km").arg(km);
        }
        QString label = call;
        if (!st.comment.isEmpty()) label += "  —  " + st.comment;
        label += QString("   (%1%2)").arg(age, dist);
        if (st.qrt) label += "   QRT " + st.qrtAt.toString("HH:mm");
        if (m_audio && m_audio->stations().contains(call.toUpper())) {
            const int lv = m_audio->stations().value(call.toUpper()).average();
            const auto v = m_audio->verdict(call);
            label += QString("   🔊%1%2").arg(lv).arg(v == AudioLevels::Verdict::Low ? " low"
                                                  : v == AudioLevels::Verdict::High ? " high" : "");
        }

        QTreeWidgetItem *top = new QTreeWidgetItem(m_roster);
        top->setText(0, label);
        top->setData(0, Qt::UserRole, call);
        top->setData(0, Qt::UserRole + 1, "direct");
        // A precise "lat;lon" shows as its grid square — familiar to the eye;
        // the map still places the pin at the exact spot.
        const QString kgDisp = (havePos && kg.contains(';')) ? Geo::latLonToGrid(la, lo) : kg;
        top->setToolTip(0, QString("%1%2 — heard %3 ago. Double-click to DM.")
                           .arg(call, kgDisp.isEmpty() ? QString() : (" (" + kgDisp + ")"), age));
        if (secs > 1800 || st.qrt) top->setForeground(0, QBrush(QColor("#888")));

        // Children = who this station can relay to: its beaconed neighbours
        // plus anyone discovered via Pathfinder. Exclude us and itself.
        QSet<QString> reach(st.neighbors.begin(), st.neighbors.end());
        reach += m_pathReach.value(call);
        reach.remove(m_me);
        reach.remove(call);
        QList<QString> kids = reach.values();
        std::sort(kids.begin(), kids.end());
        bool hasHidden = false;
        for (const QString &n : kids) {
            const bool alsoDirect = m_stations.contains(n);
            const bool viaPath = m_pathReach.value(call).contains(n);
            QTreeWidgetItem *c = new QTreeWidgetItem(top);
            c->setText(0, QString("%1  —  via %2  (%3%4)")
                          .arg(n, call, alsoDirect ? "also direct" : "relay only",
                               viaPath ? ", pathfinder" : ""));
            c->setData(0, Qt::UserRole, n);
            c->setData(0, Qt::UserRole + 1, "relay");
            c->setData(0, Qt::UserRole + 2, call);   // the relay to reach n through
            if (!alsoDirect) c->setForeground(0, QBrush(QColor("#6cb6ff")));
            if (!alsoDirect) hasHidden = true;
        }
        // A station we can only reach through this one must not hide under a
        // collapsed (+): open it (the operator can still collapse it).
        top->setExpanded(m_expanded.contains(call) || (hasHidden && !m_collapsedByUser.contains(call)));
    }
    fitRosterWidth();
    remoteRosterSoon();
}

// Clear every room's local view at once — no prompt. Local only: nothing is
// sent on air, and the history files are rewritten empty.
void MainWindow::clearAllRooms()
{
    for (auto it = m_logs.begin(); it != m_logs.end(); ++it) {
        m_history[it.key()].clear();
        if (it.value()) it.value()->clear();
    }
    saveHistory();
#ifdef MESH25_DRILL
    // Drill build: also forget every heard station, so the roster and the
    // network map start EMPTY at the moment the operator chooses — right
    // before rolling a recorded take. (Not persisted anyway; this just avoids
    // a restart.) Stations reappear as they are heard again.
    m_stations.clear();
    m_expanded.clear();
    refreshRoster();
    pushNetMap();
#endif
}

// Size the Stations-on-Air panel to its widest entry, so new stations show in
// full without dragging the splitter. Grows and shrinks with the roster,
// bounded so the chat area always keeps most of the window.
void MainWindow::fitRosterWidth()
{
    if (!m_split || !m_roster) return;
    const int total = m_split->width();
    if (total <= 0) return;                       // not laid out yet
    // Pre-show the splitter only has a tiny default width: sizing against it
    // computes a negative chat pane, which collapses to 0 and STAYS collapsed
    // (the roster then fills the whole window). Keep the 180/500 startup
    // sizes until the window is actually on screen.
    if (!m_split->isVisible()) return;
    m_roster->ensurePolished();                   // stylesheet font applied before measuring

    // Measure the widest VISIBLE entry directly (text + its tree indent).
    // columnWidth() can't be used: the last column stretches to the panel, so
    // it would report the panel's own width and the panel could never shrink.
    int widest = 0;
    for (QTreeWidgetItemIterator it(m_roster); *it; ++it) {
        QTreeWidgetItem *item = *it;
        bool shown = !item->isHidden();
        for (QTreeWidgetItem *p = item->parent(); shown && p; p = p->parent())
            shown = p->isExpanded();               // collapsed branch: not on screen
        if (!shown) continue;
        int depth = 0;
        for (QTreeWidgetItem *p = item->parent(); p; p = p->parent()) ++depth;
        // Measure with the font the roster actually DRAWS with: the theme's
        // stylesheet font-size lands on the widget, not on the items, so
        // item->font(0) is the plain default and under-measures the text.
        const QFontMetrics fm = item->data(0, Qt::FontRole).isValid()
                              ? QFontMetrics(item->font(0))
                              : m_roster->fontMetrics();
        const int w = fm.horizontalAdvance(item->text(0))
                    + (depth + 1) * m_roster->indentation();   // +1: root decoration
        widest = qMax(widest, w);
    }
    int need = widest
             + m_roster->frameWidth() * 2
             + 2 * m_roster->style()->pixelMetric(QStyle::PM_FocusFrameHMargin)
             + 24;                                 // item padding + breathing room
    if (m_roster->verticalScrollBar() && m_roster->verticalScrollBar()->isVisible())
        need += m_roster->verticalScrollBar()->width();

    const int minW = 150;                          // fits the STATIONS ON AIR header
    const int maxW = total * 45 / 100;             // never more than 45% of the window
    const int left = qBound(minW, need, qMax(minW, maxW));

    const QList<int> cur = m_split->sizes();
    if (!cur.isEmpty() && qAbs(cur.first() - left) < 4) return;   // already fits
    m_split->setSizes(QList<int>{left, total - left - m_split->handleWidth()});
}

// ---- tabs -----------------------------------------------------------------

QTextEdit *MainWindow::ensureTab(const QString &key, const QString &display, bool closable)
{
    if (m_logs.contains(key))
        return m_logs.value(key);

    QTextEdit *log = new QTextEdit(m_tabs);
    log->setReadOnly(true);
    log->setProperty("channel", key);
    m_logs.insert(key, log);
    m_display.insert(key, display);
    m_history.insert(key, QList<Msg>());

    const int idx = m_tabs->addTab(log, display);
    if (!closable)
        m_tabs->tabBar()->setTabButton(idx, QTabBar::RightSide, nullptr);
    applyTabColors();   // tint this new tab if it has a room accent (e.g. EMERG)
    return log;
}

QString MainWindow::activeChannelKey() const
{
    QWidget *w = m_tabs->currentWidget();
    return w ? w->property("channel").toString() : QString("CQ");
}

QString MainWindow::roomDisplay(const QString &code) const
{
    return m_roomLabels.value(code, code);
}

void MainWindow::onTabChanged(int index)
{
    if (index < 0) return;
    QWidget *w = m_tabs->widget(index);
    const QString key = w ? w->property("channel").toString() : QString();
    if (!key.isEmpty() && m_display.contains(key))
        m_tabs->setTabText(index, m_display.value(key));
    // The APRS tab's input wants an addressee first — say so where the
    // operator is about to type.
    m_input->setPlaceholderText(key == QLatin1String("APRS")
        ? QStringLiteral("CALLSIGN message   e.g.  VA2GWM-1 QSL, meet at the CP")
        : QString());
    m_input->setFocus();
}

void MainWindow::onTabCloseRequested(int index)
{
    QWidget *w = m_tabs->widget(index);
    if (!w) return;
    const QString key = w->property("channel").toString();
    if (m_defaultCodes.contains(key))
        return;
    QJsonObject cmd;
    cmd.insert("type", "leave");
    cmd.insert("room", key);
    engineCommand(cmd);
    m_tabs->removeTab(index);
    m_logs.remove(key);
    m_display.remove(key);
    m_history.remove(key);
    w->deleteLater();
    scheduleHistorySave();   // drop the closed tab from the saved transcript
}

void MainWindow::markUnread(const QString &channelKey)
{
    if (!m_logs.contains(channelKey))
        return;
    QWidget *w = m_logs.value(channelKey);
    const int idx = m_tabs->indexOf(w);
    if (idx < 0 || idx == m_tabs->currentIndex())
        return;
    m_tabs->setTabText(idx, "● " + m_display.value(channelKey, channelKey));
}

// ---- rendering ------------------------------------------------------------

void MainWindow::appendMessage(const QString &channelKey, const QString &who,
                               const QString &text, const QString &meta, bool mine,
                               const QString &origin, const QString &day, int seq, qint64 at)
{
    QTextEdit *log = m_logs.value(channelKey, nullptr);
    if (!log) return;
    Msg m; m.who = who; m.text = text; m.meta = meta; m.mine = mine; m.system = false;
    m.origin = origin; m.day = day; m.seq = seq;
    m.at = at > 0 ? at : QDateTime::currentMSecsSinceEpoch();
    m_history[channelKey].append(m);
    log->append(msgHtml(m, currentTheme()));
    log->verticalScrollBar()->setValue(log->verticalScrollBar()->maximum());
    scheduleHistorySave();
    if (m_remote) {
        QJsonObject l{ { "chan", channelKey }, { "who", m.who }, { "text", m.text },
                       { "meta", m.meta }, { "at", m.at } };
        if (m.mine) l.insert("mine", true);
        if (m.seq > 0) { l.insert("seq", m.seq); l.insert("day", m.day); }
        m_remote->broadcast("line", l);
    }
}

void MainWindow::appendSystem(const QString &channelKey, const QString &text)
{
    const QString key = m_logs.contains(channelKey) ? channelKey : QString("CQ");
    QTextEdit *log = m_logs.value(key, nullptr);
    if (!log) return;
    Msg m; m.text = text; m.system = true;
    m_history[key].append(m);
    log->append(msgHtml(m, currentTheme()));
    log->verticalScrollBar()->setValue(log->verticalScrollBar()->maximum());
    scheduleHistorySave();
    if (m_remote)
        m_remote->broadcast("line", QJsonObject{
            { "chan", key }, { "text", text }, { "system", true },
            { "at", QDateTime::currentMSecsSinceEpoch() } });
}

void MainWindow::setStatus(const QString &text, const QString &color)
{
    m_lastStatusColor = color;
    if (!text.isEmpty())
        m_status->setText(text);
    m_status->setStyleSheet(QString("color: %1; font-size: %2px;").arg(color).arg(sysSize()));
}

QString MainWindow::verifyBadge(const QString &verification)
{
    if (verification == "Valid")       return "✓ verified";
    if (verification == "Seen")        return "✓ signed (unverified)";
    if (verification == "Invalid")     return "✗ bad signature";
    if (verification == "KeyNotFound") return "? key — fetching…";
    return QString();
}

#ifdef MESH25_DRILL
// ---- stress test (drill builds only) ---------------------------------------
//
// Same standard as a drill: Shift+Ctrl+L loads a scenario file whose root has
// a "stress" block on every station, Shift+Ctrl+R rolls ONE of them (the
// others start when they hear it), Shift+Ctrl+S stops early.
//   { "stress": { "minutes": 10, "rooms": ["CQ","WX"],
//                 "interval_s": [3, 10], "drop_percent": 0 } }
// Each station then sends "STRESS <station> NNN" at random intervals, taking
// the rooms in turn. Every numbered-chat event is logged to
// ~/.local/share/liaisonos/mesh25/stress-<station>-<time>.log, which closes
// 2 minutes after the last line so late recoveries are counted.
bool MainWindow::loadStress(const QString &file)
{
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QJsonObject st = QJsonDocument::fromJson(f.readAll()).object().value("stress").toObject();
    if (st.isEmpty()) return false;
    if (m_stressFile) { drillLog("stress: a run is in progress - Shift+Ctrl+S first"); return true; }
    m_stressMinutes = qBound(1, st.value("minutes").toInt(10), 240);
    const QJsonArray iv = st.value("interval_s").toArray();
    m_stressMinS = qBound(1, iv.size() > 0 ? iv.at(0).toInt(3) : 3, 600);
    m_stressMaxS = qBound(m_stressMinS, iv.size() > 1 ? iv.at(1).toInt(10) : 10, 600);
    m_stressDrop = qBound(0, st.value("drop_percent").toInt(0), 90);
    m_stressRooms.clear();
    for (const QJsonValue &v : st.value("rooms").toArray())
        if (!v.toString().trimmed().isEmpty()) m_stressRooms << v.toString().trimmed().toUpper();
    if (m_stressRooms.isEmpty()) m_stressRooms << "CQ";
    m_stressArmed = true;
    drillLog(QString("stress: loaded %1 - %2 min, rooms %3, every %4-%5 s, drop %6%; Shift+Ctrl+R to roll")
             .arg(QFileInfo(file).fileName()).arg(m_stressMinutes).arg(m_stressRooms.join(','))
             .arg(m_stressMinS).arg(m_stressMaxS).arg(m_stressDrop));
    return true;
}

void MainWindow::startStress()
{
    m_stressArmed = false;
    const QString dir = mesh25::dataDir();
    QDir().mkpath(dir);
    const QString me = m_me.isEmpty() ? QStringLiteral("unknown") : m_me;
    m_stressFile = new QFile(QString("%1/stress-%2-%3.log").arg(dir, me,
                     QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss")), this);
    if (!m_stressFile->open(QIODevice::WriteOnly | QIODevice::Text)) {
        drillLog("stress: cannot write " + m_stressFile->fileName());
        delete m_stressFile; m_stressFile = nullptr;
        return;
    }
    QJsonObject drop;
    drop.insert("type", "drill-drop");
    drop.insert("percent", m_stressDrop);
    sendCmd(drop);
    m_stressCount = 0;
    m_stressEnd = QDateTime::currentMSecsSinceEpoch() + m_stressMinutes * 60000LL;
    m_stressFile->write(QString("#\tstation\t%1\tstart\t%2\tminutes\t%3\tdrop\t%4\n")
                        .arg(me).arg(QDateTime::currentMSecsSinceEpoch()).arg(m_stressMinutes)
                        .arg(m_stressDrop).toUtf8());
    m_stressFile->flush();
    for (const QString &r : m_stressRooms) if (r != "CQ") joinRoom(r);
    if (!m_stressTimer) {
        m_stressTimer = new QTimer(this);
        m_stressTimer->setSingleShot(true);
        connect(m_stressTimer, &QTimer::timeout, this, &MainWindow::stressTick);
    }
    m_stressTimer->start(QRandomGenerator::global()->bounded(m_stressMinS * 1000, m_stressMaxS * 1000 + 1));
    drillLog("stress: rolling -> " + m_stressFile->fileName());
}

void MainWindow::stopStress()
{
    if (m_stressArmed && !m_stressFile) {
        m_stressArmed = false; drillLog("stress: unloaded");
        if (!drillActive()) startBeaconIfEnabled();
        return;
    }
    if (m_stressEnd == 0) { stressFinish(); return; }   // in the 2-min tail: close the log now
    m_stressEnd = 0;
    if (m_stressTimer) m_stressTimer->stop();
    drillLog("stress: stopped, log closes in 2 min");
    QTimer::singleShot(120000, this, [this]{ stressFinish(); });
}

void MainWindow::stressTick()
{
    if (!m_stressFile || m_stressEnd == 0) return;
    if (QDateTime::currentMSecsSinceEpoch() >= m_stressEnd) {
        m_stressEnd = 0;
        drillLog("stress: done sending, log closes in 2 min");
        QTimer::singleShot(120000, this, [this]{ stressFinish(); });
        return;
    }
    ++m_stressCount;
    const QString room = m_stressRooms.at((m_stressCount - 1) % m_stressRooms.size());
    QJsonObject cmd;
    cmd.insert("type", "tx");
    cmd.insert("to", room);
    cmd.insert("text", QString("STRESS %1 %2").arg(m_me).arg(m_stressCount, 3, 10, QChar('0')));
    sendCmd(cmd);
    m_stressTimer->start(QRandomGenerator::global()->bounded(m_stressMinS * 1000, m_stressMaxS * 1000 + 1));
}

void MainWindow::stressFinish()
{
    if (!m_stressFile) return;
    m_stressFile->write(QString("#\tend\t%1\n").arg(QDateTime::currentMSecsSinceEpoch()).toUtf8());
    m_stressFile->close();
    drillLog("stress: log closed " + m_stressFile->fileName());
    m_stressFile->deleteLater();
    m_stressFile = nullptr;
    if (!drillActive()) startBeaconIfEnabled();   // test over: Beacon menu applies again
}

// One TSV line per numbered-chat event:
//   ms  type  from  channel  day  seq  late  via  extra
void MainWindow::stressLog(const QString &type, const QJsonObject &o)
{
    static const QStringList wanted = { "tx", "rx", "chat-gap", "chat-lost", "chat-request",
                                        "chat-resent", "drill-dropped", "qrt",
                                        "recovery-skipped", "queued", "unqueued", "channel" };
    if (!wanted.contains(type)) return;
    QString from = o.value("from").toString();
    QString extra;
    if (type == "tx") from = m_me;
    if (type == "rx" || type == "tx") extra = o.value("message").toString();
    if (type == "chat-request") {
        QStringList n;
        for (const QJsonValue &v : o.value("seqs").toArray()) n << v.toString();
        extra = n.join(',');
    }
    if (type == "chat-resent" || type == "recovery-skipped") extra = o.value("key").toString();
    if (type == "queued" || type == "unqueued") extra = o.value("message").toString();
    if (type == "channel")
        extra = QString("%1|%2|%3|%4|%5|%6").arg(o.value("state").toString())
                    .arg(o.value("occupancy").toInt()).arg(o.value("holes").toInt())
                    .arg(o.value("active").toInt()).arg(o.value("allowance").toInt())
                    .arg(o.value("waiting").toInt());
    const QStringList f = {
        QString::number(QDateTime::currentMSecsSinceEpoch()), type, from,
        o.value("channel").toString(), o.value("day").toString(),
        QString::number(o.value("seq").toInt()), o.value("late").toBool() ? "1" : "0",
        o.value("via").toString(), extra,
        QString::number((qint64) o.value("waited").toDouble()),
        QString::number(o.value("bundle").toInt()) };
    QString line = f.join('\t');
    line.replace('\n', ' ');
    m_stressFile->write((line + '\n').toUtf8());
    m_stressFile->flush();
}
#endif

// The main window's title, built in ONE place: the callsign once it is known,
// and the radio this copy runs on - so two copies can be told apart. (Two of
// the three places that set the title used to drop the radio's name.)
QString MainWindow::titleText() const
{
    QString t = QStringLiteral("Mesh25");
    if (!m_me.isEmpty()) t += QStringLiteral(" — ") + m_me;
    if (!mesh25::instanceName().isEmpty()) t += QStringLiteral("  [") + mesh25::instanceLabel() + QStringLiteral("]");
    return t;
}
