//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : Mesh25 main window. Tabbed rooms/DMs driven by the in-process
//           MeshEngine (engineEvent/command), no external bridge. View menu:
//           Dark/Light palette, font size, custom colours (persisted).
//

#include "MainWindow.h"
#include "WindowMemory.h"
#include "MailWindow.h"
#include "NetMapWindow.h"
#include "Geo.h"
#include "MeshEngine.h"
#ifdef MESH25_DRILL
#include "ScenarioRunner.h"
#endif
#include "KissTnc.h"
#include "Keystore.h"
#include "Crypto.h"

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
    setWindowTitle("Mesh25");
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

    m_tabs = new QTabWidget(central);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);
    connect(m_tabs, &QTabWidget::currentChanged,    this, &MainWindow::onTabChanged);
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, &MainWindow::onTabCloseRequested);

    QWidget *corner = new QWidget(m_tabs);
    QHBoxLayout *cornerLay = new QHBoxLayout(corner);
    cornerLay->setContentsMargins(0, 0, 0, 0);
    cornerLay->setSpacing(4);
    QPushButton *joinBtn = new QPushButton("＋ Room", corner);
    joinBtn->setToolTip("Join a chat room (1-6 letters/digits, e.g. NET1)");
    QPushButton *dmBtn = new QPushButton("✉ DM", corner);
    dmBtn->setToolTip("Private message to one station (callsign, e.g. VA2GWM or VA2GWM-7)");
    QPushButton *clearBtn = new QPushButton("🗑 Clear", corner);
    clearBtn->setToolTip("Clear the messages shown in the current room (Ctrl+L)");
    cornerLay->addWidget(joinBtn);
    cornerLay->addWidget(dmBtn);
    cornerLay->addWidget(clearBtn);
    connect(joinBtn, &QPushButton::clicked, this, &MainWindow::promptJoinRoom);
    connect(dmBtn,   &QPushButton::clicked, this, &MainWindow::promptNewDm);
    connect(clearBtn, &QPushButton::clicked, this, &MainWindow::clearCurrentRoom);
    m_tabs->setCornerWidget(corner, Qt::TopRightCorner);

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
        m.addAction(QString("🔐 Mark %1's key verified").arg(call), this, [this, call]() {
            QJsonObject c; c.insert("type", "key-verify"); c.insert("call", call); engineCommand(c);
        });
        m.addAction(QString("🔁 Re-fetch %1's key").arg(call), this, [this, call]() {
            QJsonObject c; c.insert("type", "key-request"); c.insert("call", call); engineCommand(c);
        });
        m.exec(m_roster->viewport()->mapToGlobal(p));
    });
    connect(m_roster, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem *it) {
        if (it) m_expanded.insert(it->data(0, Qt::UserRole).toString());
        fitRosterWidth();
    });
    connect(m_roster, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem *it) {
        if (it) m_expanded.remove(it->data(0, Qt::UserRole).toString());
        fitRosterWidth();
    });

    m_split = new QSplitter(Qt::Horizontal, central);
    m_split->addWidget(rosterPanel);
    m_split->addWidget(m_tabs);
    m_split->setStretchFactor(0, 0);
    m_split->setStretchFactor(1, 1);
    m_split->setSizes(QList<int>{180, 500});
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
    connect(beacon->addAction("Interval…"),    &QAction::triggered, this, &MainWindow::setBeaconInterval);
    connect(beacon->addAction("Beacon text…"), &QAction::triggered, this, &MainWindow::setBeaconText);
    beacon->addSeparator();
    m_beaconAtStartAction = beacon->addAction("Beacon on startup");
    m_beaconAtStartAction->setCheckable(true);
    m_beaconAtStartAction->setChecked(m_beaconAtStart);
    connect(m_beaconAtStartAction, &QAction::toggled, this, &MainWindow::toggleBeaconAtStart);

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
    QAction *mesh = net->addAction("Send via mesh…");
    mesh->setShortcut(QKeySequence("Ctrl+Shift+M"));
    connect(mesh, &QAction::triggered, this, [this]() { sendMesh(false); });
    connect(net->addAction("Send URGENT via mesh… (Emergency)"), &QAction::triggered,
            this, [this]() { sendMesh(true); });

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
}

void MainWindow::sendMesh(bool urgent)
{
    bool ok = false;
    QString dest = QInputDialog::getText(this, "Send via mesh",
        "Destination station (routed over relays, up to 2 hops):",
        QLineEdit::Normal, "", &ok).trimmed().toUpper();
    if (!ok || dest.isEmpty()) return;
    static const QRegularExpression re("^[A-Z0-9]{1,6}(-([0-9]|1[0-5]))?$");
    if (!re.match(dest).hasMatch()) {
        appendSystem(activeChannelKey(), QString("Mesh: invalid callsign '%1'.").arg(dest));
        return;
    }
    QString text = QInputDialog::getText(this, "Send via mesh",
        QString("Message to %1 (routed):").arg(dest), QLineEdit::Normal, "", &ok).trimmed();
    if (!ok || text.isEmpty()) return;

    QJsonObject cmd;
    cmd.insert("type", "mesh");
    cmd.insert("dest", dest);
    cmd.insert("text", text);
    if (urgent) cmd.insert("urgent", true);
    engineCommand(cmd);

    // Show our own sent mesh message in a tab for the destination.
    ensureTab(dest, dest, /*closable=*/true);
    const QString tag = urgent ? "via mesh · URGENT" : "via mesh";
    appendMessage(dest, m_me.isEmpty() ? "me" : m_me, text,
                  QDateTime::currentDateTime().toString("HH:mm:ss") + " · " + tag, /*mine=*/true);
    if (m_logs.contains(dest)) m_tabs->setCurrentWidget(m_logs.value(dest));
    setStatus(QString("%1Mesh → %2 …").arg(urgent ? "⚠ URGENT " : "", dest), "#6cb6ff");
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
        m_gpsLabel->setStyleSheet("color: #4ade80; font-size: 11px;");   // green = live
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

void MainWindow::openNetworkMap()
{
    if (!m_netmap) {
        // No parent → the WM treats it as a fully independent window (not
        // "transient for" the main window), so it won't stay pinned on top and
        // can be moved/sent behind — important on a small tablet.
        m_netmap = new NetMapWindow(nullptr);
        WindowMemory::attach(m_netmap, "netmap");
        m_netmap->setAttribute(Qt::WA_QuitOnClose, false);   // closing it won't quit the app
        connect(m_netmap, &NetMapWindow::refreshRequested, this, &MainWindow::pushNetMap);
        connect(m_netmap, &NetMapWindow::stationActivated, this, [this](const QString &c) {
            if (!c.isEmpty() && c != m_me) openDmTo(c);   // don't DM yourself
        });
        connect(m_netmap, &NetMapWindow::mailRequested, this, [this](const QString &c) {
            if (c.isEmpty()) return;
            MailWindow *m = mailbox();
            m->show(); m->raise(); m->activateWindow();
            m->openCompose(c);                            // compose addressed to this station
        });
    }
    applyThemeToCompanions();   // match the current Dark/Light theme
    m_netmap->show(); m_netmap->raise(); m_netmap->activateWindow();
    pushNetMap();
}

void MainWindow::pushNetMap()
{
    if (!m_netmap) return;
    QVector<NetMapWindow::Node> nodes;

    // Self node (from our own grid).
    NetMapWindow::Node self;
    self.call = m_me.isEmpty() ? "me" : m_me;
    self.me = true;
    self.grid = myGrid();
    self.lastHeard = QDateTime::currentMSecsSinceEpoch();
    double la, lo;
    if (Geo::gridToLatLon(self.grid, la, lo)) { self.hasPos = true; self.lat = la; self.lon = lo; }
    // Our direct neighbors = everyone currently in the roster.
    self.neighbors = m_stations.keys();
    nodes.append(self);

    for (auto it = m_stations.constBegin(); it != m_stations.constEnd(); ++it) {
        NetMapWindow::Node n;
        n.call = it.key();
        n.grid = it.value().grid;
        n.neighbors = it.value().neighbors;
        n.lastHeard = it.value().lastHeard.toMSecsSinceEpoch();
        if (Geo::gridToLatLon(n.grid, la, lo)) { n.hasPos = true; n.lat = la; n.lon = lo; }
        nodes.append(n);
    }
    m_netmap->setData(nodes);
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
    const QString accent = "#27a85a";
    const QString html = QString(
        "<div style='font-size:13px; line-height:1.45;'>"
        "<h2 style='color:%1;'>Mesh25 — Quick guide</h2>"
        "<p><i>Scroll down for the French version · Voir plus bas pour le français.</i></p>"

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

        "<h3 style='color:%1;'>Mesh send &amp; Pathfinder</h3>"
        "<p><b>Send via mesh</b> (Ctrl+Shift+M) routes a message up to 2 hops over relays; "
        "the URGENT option bypasses pacing for emergencies. <b>Pathfinder</b> (Ctrl+F) finds "
        "who can relay to a station you can't hear directly.</p>"

        "<h3 style='color:%1;'>Network map</h3>"
        "<p>Who-hears-whom (A→B: A hears B). Drag nodes, wheel to zoom, <b>Re-layout</b> to "
        "auto-spread. <b>Right-click a node</b>: Chat, Mail, QRZ lookup, or Map (Map needs a "
        "beacon-supplied grid).</p>"

        "<h3 style='color:%1;'>Keys</h3>"
        "<p>Keys are public — they authenticate a callsign, they don't hide the message. "
        "First key seen is auto-accepted (TOFU); a changed key raises an alert. Use "
        "<b>Get keys from net</b> to fetch, and verify a station by reading its fingerprint "
        "aloud.</p>"

        "<hr>"

        "<h2 style='color:%1;'>Mesh25 — Guide rapide</h2>"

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

        "<h3 style='color:%1;'>Envoi mesh et Pathfinder</h3>"
        "<p><b>Send via mesh</b> (Ctrl+Maj+M) achemine un message sur un maximum de 2 sauts "
        "via des relais ; l'option URGENT contourne la temporisation en situation d'urgence. "
        "<b>Pathfinder</b> (Ctrl+F) trouve qui peut relayer vers une station hors de portée "
        "directe.</p>"

        "<h3 style='color:%1;'>Carte réseau</h3>"
        "<p>Qui-entend-qui (A→B : A entend B). Déplacez les nœuds, zoom à la molette, "
        "<b>Re-layout</b> pour réétaler. <b>Clic droit sur un nœud</b> : Chat, Courriel, "
        "recherche QRZ ou Carte (la Carte exige un locator reçu par balise).</p>"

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
    const QString accent  = "#27a85a";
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
        QJsonObject rc; rc.insert("type", "relay");
        rc.insert("via", via); rc.insert("target", target); rc.insert("text", text);
        engineCommand(rc);
        setStatus(QString("Relaying to %1 via %2…").arg(target, via), "#6cb6ff");
    });

    // Clear our pointers when it closes.
    connect(dlg, &QObject::destroyed, this, [this]() {
        m_pathDialog = nullptr; m_pathList = nullptr; m_pathTarget.clear();
    });

    m_pathDialog = dlg;
    m_pathList = list;
    dlg->show();
}

MailWindow *MainWindow::mailbox()
{
    if (!m_mail) {
        // Parentless → independent window, not pinned on top of the main window.
        m_mail = new MailWindow(m_me, nullptr);
        WindowMemory::attach(m_mail, "mail");
        m_mail->setAttribute(Qt::WA_QuitOnClose, false);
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
        t.sys="#999"; t.nameMine="#157a3a"; t.nameOther="#1e5fb0"; t.border="#cccccc";
        t.inputBg="#ffffff"; t.tabBg="#e4e4e4"; t.tabText="#333"; t.tabSelBg="#ffffff";
        t.btnBg="#1f8f4a"; t.btnHover="#27a85a";
    } else { // Dark
        t.winBg="#111"; t.panelBg="#0b0b0b"; t.text="#eee"; t.meta="#888";
        t.sys="#777"; t.nameMine="#4ade80"; t.nameOther="#6cb6ff"; t.border="#222";
        t.inputBg="#1a1a1a"; t.tabBg="#1a1a1a"; t.tabText="#bbb"; t.tabSelBg="#0b0b0b";
        t.btnBg="#1f6f3f"; t.btnHover="#268a4e";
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
        "QListWidget::item:selected { background: #1f8f4a; color: #fff; }"
        "QTableWidget { background: %2; border: 1px solid %5; color: %3; gridline-color: %5; }"
        "QTableWidget::item:selected { background: #1f8f4a; color: #fff; }"
        "QHeaderView::section { background: %6; color: %3; border: 1px solid %5; padding: 4px; }"
        "QLineEdit, QComboBox { background: %4; border: 1px solid %5; padding: 6px; color: %3; font-size: %8px; }"
        "QComboBox QAbstractItemView { background: %2; color: %3; selection-background-color: #1f8f4a; }"
        "QPushButton { background: #1f8f4a; border: none; padding: 6px 12px; color: #fff; font-weight: bold; font-size: %7px; }"
        "QPushButton:hover, QPushButton:checked { background: #27a85a; }"
        "QPushButton:disabled { background: #555; color: #999; }")
        .arg(t.winBg, t.panelBg, t.text, t.inputBg, t.border, t.tabBg)
        .arg(uiSize()).arg(m_fontSize);
}

void MainWindow::applyThemeToCompanions()
{
    const bool dark = (m_themeName != "Light");
    if (m_mail)    m_mail->setStyleSheet(companionStyle());
    if (m_keysWin) m_keysWin->setStyleSheet(companionStyle());
    if (m_netmap)  m_netmap->applyTheme(dark);   // the map owns its own themed styling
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
    const QString nameColor = m.mine ? t.nameMine : t.nameOther;
    return QString(
        "<div style='margin:5px 0;'>"
        "<span style='color:%1; font-weight:bold; font-size:%2px;'>%3</span>"
        "<span style='color:%4; font-size:%5px;'> &nbsp;%6</span><br>"
        "<span style='color:%7; font-size:%2px;'>%8</span></div>")
        .arg(nameColor).arg(m_fontSize).arg(m.who.toHtmlEscaped())
        .arg(t.meta).arg(metaSize()).arg(m.meta.toHtmlEscaped())
        .arg(t.text, m.text.toHtmlEscaped());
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
    QSettings s("LiaisonOS", "QtChattervox");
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
    QSettings s("LiaisonOS", "QtChattervox");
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
    s.setValue("parkHostEnabled", m_parkHostEnabled);
}

// ---- chat transcript persistence ------------------------------------------

QString MainWindow::historyPath() const
{
    return QDir::homePath() + "/.local/share/liaisonos/qtchattervox/history.json";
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
    // Closing the window stops the mode. The engine runs in-process (no child
    // to reap), so the old QProcess-bridge crash-on-shutdown class of bug is gone.
    saveHistory();   // persist transcripts so rooms come back on next launch
    // Close companion windows (the net map is parentless) so they don't linger.
    if (m_netmap)  m_netmap->close();
    if (m_mail)    m_mail->close();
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
        if (!f.exists()) f.setFileName(QDir::homePath() + "/.config/emcomm-tools/user.json");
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

    appendSystem("CQ", QString("Opening TNC: %1").arg(m_kissDevice));
    m_engine->start();                 // emits 'ready'
    m_tnc->open(m_kissDevice, m_baud); // connects + emits status open/close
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
            for (int i = 0; i < m_tabs->count(); ++i) {
                QWidget *w = m_tabs->widget(i);
                if (w && w->property("channel").toString() == room) {
                    m_tabs->setCurrentIndex(i); break;
                }
            }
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
    const QString dir = QDir::homePath() + "/.local/share/liaisonos/mesh25";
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
    setWindowTitle(QString("Mesh25 — %1").arg(m_me));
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

    if (!m_scenario) {
        m_scenario = new ScenarioRunner(m_engine, this);
        connect(m_scenario, &ScenarioRunner::statusChanged, this,
                [this](const QString &t) { drillLog(t); });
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
    if (!m_scenario || m_scenario->state() == ScenarioRunner::State::Empty) {
        drillLog("Roll ignored: no scenario loaded.");
        return;
    }
    m_scenario->roll();
}

void MainWindow::stopScenario()
{
    if (m_typeTimer) m_typeTimer->stop();
    m_typeText.clear();
    if (m_input) m_input->clear();
    if (!m_scenario) return;
    m_scenario->stop();
}
#endif

void MainWindow::onEngineEvent(const QString &type, const QVariantMap &data)
{
    handleEvent(type, QJsonObject::fromVariantMap(data));
#ifdef MESH25_DRILL
    // A loaded scenario watches the same event stream the GUI does, so its
    // cues fire on what this station actually heard.
    if (m_scenario) m_scenario->onEvent(type, data);
#endif
}

void MainWindow::handleEvent(const QString &type, const QJsonObject &o)
{
    if (type == "ready") {
        const QString call = o.value("callsign").toString();
        const int ssid = o.value("ssid").toInt(0);
        // Prefer the engine's own routing address when it reports one.
        const QString addr = o.value("addr").toString();
        m_me = !addr.isEmpty() ? addr
                               : (ssid > 0 ? QString("%1-%2").arg(call).arg(ssid) : call);
        const bool signing = o.value("signing").toBool(false);
        setWindowTitle(QString("Mesh25 — %1").arg(m_me));
        setStatus(QString("Ready as %1%2")
                      .arg(m_me, signing ? "  (signing on)" : "  (unsigned)"), "#4ade80");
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
            if (m_netmap && m_netmap->isVisible()) pushNetMap();
        }
    }
    else if (type == "beacon-sent") {
        // our own beacon went out — no roster entry (we don't list ourselves)
    }
    else if (type == "mail") {
        const QString from = o.value("from").toString();
        const QString parkedVia = o.value("parkedVia").toString();
        mailbox()->addIncoming(from, o.value("subject").toString(),
                               o.value("body").toString(),
                               o.value("verification").toString(),
                               (qint64) o.value("ts").toDouble(), parkedVia);
        markHeard(from);
        setStatus(parkedVia.isEmpty()
                      ? QString("✉ New mail from %1 — Ctrl+M to open").arg(from)
                      : QString("✉ Mail from %1 (parked via %2) — Ctrl+M").arg(from, parkedVia), "#6cb6ff");
    }
    else if (type == "mail-sent") {
        // GUI already records Sent on compose; nothing to do.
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
                      .arg(o.value("host").toString()), "#4ade80");
    }
    else if (type == "park-delivered") {   // recipient picked it up from the host
        mailbox()->markAcked(o.value("id").toString());
        setStatus(QString("✓ %1 picked up your parked mail")
                      .arg(o.value("to").toString()), "#4ade80");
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
                     : "Mailbox station off", en ? "#4ade80" : "#888");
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
                      .arg(o.value("call").toString(), o.value("fingerprint").toString()), "#4ade80");
    }
    else if (type == "identity-exported") {
        if (o.value("ok").toBool())
            setStatus(QString("⬆ Identity exported to %1 — import it on your other station")
                          .arg(o.value("path").toString()), "#4ade80");
        else
            setStatus("⚠ Identity export failed (check the path/permissions)", "#cc4444");
    }
    else if (type == "identity-imported") {
        if (o.value("ok").toBool())
            setStatus(QString("⬇ Identity imported (fingerprint %1) — this station now signs with it")
                          .arg(o.value("fingerprint").toString()), "#4ade80");
        else
            setStatus("⚠ Identity import failed (not a valid keystore file?)", "#cc4444");
    }
    else if (type == "key-learned") {
        setStatus(QString("🔑 Learned %1's key (%2) — its messages now verify")
                      .arg(o.value("from").toString(), o.value("fingerprint").toString()), "#4ade80");
        if (m_keysWin && m_keysWin->isVisible()) { QJsonObject q; q.insert("type","keys-list"); engineCommand(q); }
    }
    else if (type == "key-verified") {
        setStatus(QString("🔐 %1's key marked VERIFIED").arg(o.value("call").toString()), "#4ade80");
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
        if (m_pathList && target == m_pathTarget) {
            const QString from = o.value("from").toString();
            const int age = o.value("ageSec").toInt(0);
            const QString ageStr = age <= 0 ? "direct — hears your query"
                                 : age < 60  ? QString("heard %1s ago").arg(age)
                                             : QString("heard %1m ago").arg(age / 60);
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
            QString meta = QString("%1 · via %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss"), via);
            const QString badge = verifyBadge(v);
            if (!badge.isEmpty()) meta += " · " + badge;
            appendMessage(origin, origin, text, meta, /*mine=*/false);
            markUnread(origin);
            markHeard(via);           // the relay is the station we heard directly
            if (!origin.isEmpty()) m_pathReach[via].insert(origin);  // origin reachable via it
        }
    }
    else if (type == "relay-sent") {
        setStatus(QString("Relayed to %1 via %2").arg(o.value("target").toString(),
                                                      o.value("via").toString()), "#4ade80");
    }
    else if (type == "relayed-out") {
        setStatus(QString("↪ Relayed %1 → %2 (you helped the net)")
                      .arg(o.value("origin").toString(), o.value("target").toString()), "#6cb6ff");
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
            setStatus(QString("✓ Mesh delivered to %1").arg(dest), "#4ade80");
        } else {
            setStatus(QString("✓ Mesh ack from %1").arg(from), "#4ade80");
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
            setStatus("TNC open — on air", "#4ade80");
            m_send->setEnabled(true);
            m_input->setEnabled(true);
            m_input->setFocus();
        } else if (state == "close") {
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
        const QString channel = o.value("channel").toString();
        const QString kind    = o.value("kind").toString();
        const QString v       = o.value("verification").toString();
        const QString display = (kind == "dm") ? from : roomDisplay(channel);
        ensureTab(channel, display, /*closable=*/ !m_defaultCodes.contains(channel));

        QString meta = QDateTime::currentDateTime().toString("HH:mm:ss");
        const QString badge = verifyBadge(v);
        if (!badge.isEmpty()) meta += " · " + badge;
        appendMessage(channel, from, msg, meta, /*mine=*/false);
        markUnread(channel);
        markHeard(from);              // heard them directly → onto the roster/map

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
        const QString when = QDateTime::currentDateTime().toString("HH:mm:ss");
        appendMessage(channel, m_me.isEmpty() ? "me" : m_me, msg, when, /*mine=*/true);
    }
    else if (type == "error") {
        appendSystem(activeChannelKey(), QString("[error] %1").arg(o.value("error").toString()));
    }
}

// ---- sending --------------------------------------------------------------

void MainWindow::sendCurrent()
{
    const QString text = m_input->text().trimmed();
    if (text.isEmpty())
        return;
    const QString to = activeChannelKey();
    if (to.isEmpty())
        return;
    QJsonObject cmd;
    cmd.insert("type", "tx");
    cmd.insert("to", to);
    cmd.insert("text", text);
    engineCommand(cmd);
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
    if (m_logs.contains(callsign))
        m_tabs->setCurrentWidget(m_logs.value(callsign));
    m_input->setFocus();
}

// ---- beacons / Stations-on-Air roster -------------------------------------

void MainWindow::startBeaconIfEnabled()
{
#ifdef MESH25_DRILL
    // Drill build: NO automatic beacons, whatever the Beacon menu says. On a
    // recorded take every beacon must come from a scenario cue or Ctrl+B, so a
    // station never shows up on a network map before its moment.
    return;
#endif
    if (!m_beaconEnabled || !m_ready || !m_engine)
        return;
    QJsonObject cmd;
    cmd.insert("type", "beacon");
    cmd.insert("action", "start");
    cmd.insert("intervalMin", m_beaconInterval);
    cmd.insert("text", m_beaconText);
    cmd.insert("grid", myGrid());
    cmd.insert("gpsTime", gpsFixFresh());   // Slice 7: GPS → aligned-slot beacons
    engineCommand(cmd);
    m_beaconUsedGps = gpsFixFresh();
}

void MainWindow::toggleBeacon(bool on)
{
    m_beaconEnabled = on;
    saveSettings();
    if (on) {
        startBeaconIfEnabled();
        setStatus(QString("Beaconing every %1 min: \"%2\"").arg(m_beaconInterval).arg(m_beaconText), "#4ade80");
    } else if (m_engine) {
        QJsonObject cmd; cmd.insert("type", "beacon"); cmd.insert("action", "stop");
        engineCommand(cmd);
        setStatus("Beacon off", "#888");
    }
}

void MainWindow::setBeaconInterval()
{
    bool ok = false;
    const int v = QInputDialog::getInt(this, "Beacon interval",
        "Minutes between beacons (5–60):", m_beaconInterval, 5, 60, 1, &ok);
    if (!ok) return;
    m_beaconInterval = v;
    saveSettings();
    if (m_beaconEnabled) startBeaconIfEnabled();   // re-arm with new interval
}

void MainWindow::setBeaconText()
{
    bool ok = false;
    const QString t = QInputDialog::getText(this, "Beacon text",
        "Short presence text (e.g. QRV, QTH, freq):",
        QLineEdit::Normal, m_beaconText, &ok).trimmed();
    if (!ok) return;
    m_beaconText = t.isEmpty() ? "QRV" : t;
    saveSettings();
    if (m_beaconEnabled) startBeaconIfEnabled();   // re-arm + beacon now with new text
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
    engineCommand(cmd);
    setStatus(QString("Beacon sent: \"%1\"").arg(m_beaconText), "#4ade80");
}

void MainWindow::toggleBeaconAtStart(bool on)
{
    m_beaconAtStart = on;
    saveSettings();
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
                 : "Mailbox station mode off", on ? "#4ade80" : "#888");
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
        t->setForeground(QColor(me ? "#6cb6ff" : ver ? "#4ade80" : "#e0a33a"));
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
    // A relay-only station → relay a message to it via its parent.
    const QString via = it->data(0, Qt::UserRole + 2).toString();
    if (via.isEmpty()) return;
    bool ok = false;
    const QString text = QInputDialog::getText(this, "Relay message",
        QString("Message to %1 via relay %2:").arg(call, via),
        QLineEdit::Normal, "", &ok).trimmed();
    if (!ok || text.isEmpty()) return;
    QJsonObject rc; rc.insert("type", "relay");
    rc.insert("via", via); rc.insert("target", call); rc.insert("text", text);
    engineCommand(rc);
    setStatus(QString("Relaying to %1 via %2…").arg(call, via), "#6cb6ff");
}

void MainWindow::upsertStation(const QString &callsign, const QString &comment,
                               const QString &grid, const QStringList &neighbors)
{
    Station &st = m_stations[callsign];
    st.comment = comment;
    if (!grid.isEmpty()) st.grid = grid;
    if (!neighbors.isEmpty()) st.neighbors = neighbors;
    st.lastHeard = QDateTime::currentDateTime();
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
    refreshRoster();
    if (m_netmap && m_netmap->isVisible())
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
    const bool haveMine = Geo::gridToLatLon(myGrid(), myLa, myLo);

    for (const QString &call : calls) {
        const Station &st = m_stations[call];
        const qint64 secs = st.lastHeard.secsTo(now);
        QString age = secs < 60 ? "now"
                    : secs < 3600 ? QString("%1m").arg(secs / 60)
                    : QString("%1h").arg(secs / 3600);
        QString dist;
        double la, lo;
        if (haveMine && Geo::gridToLatLon(st.grid, la, lo)) {
            const int km = (int) std::lround(Geo::distanceKm(myLa, myLo, la, lo));
            dist = QString(" · %1 km").arg(km);
        }
        QString label = call;
        if (!st.comment.isEmpty()) label += "  —  " + st.comment;
        label += QString("   (%1%2)").arg(age, dist);

        QTreeWidgetItem *top = new QTreeWidgetItem(m_roster);
        top->setText(0, label);
        top->setData(0, Qt::UserRole, call);
        top->setData(0, Qt::UserRole + 1, "direct");
        top->setToolTip(0, QString("%1%2 — heard %3 ago. Double-click to DM.")
                           .arg(call, st.grid.isEmpty() ? QString() : (" (" + st.grid + ")"), age));
        if (secs > 1800) top->setForeground(0, QBrush(QColor("#888")));

        // Children = who this station can relay to: its beaconed neighbours
        // plus anyone discovered via Pathfinder. Exclude us and itself.
        QSet<QString> reach(st.neighbors.begin(), st.neighbors.end());
        reach += m_pathReach.value(call);
        reach.remove(m_me);
        reach.remove(call);
        QList<QString> kids = reach.values();
        std::sort(kids.begin(), kids.end());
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
        }
        top->setExpanded(m_expanded.contains(call));
    }
    fitRosterWidth();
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
                               const QString &text, const QString &meta, bool mine)
{
    QTextEdit *log = m_logs.value(channelKey, nullptr);
    if (!log) return;
    Msg m; m.who = who; m.text = text; m.meta = meta; m.mine = mine; m.system = false;
    m_history[channelKey].append(m);
    log->append(msgHtml(m, currentTheme()));
    log->verticalScrollBar()->setValue(log->verticalScrollBar()->maximum());
    scheduleHistorySave();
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
