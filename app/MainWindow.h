//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : QtChattervox main window. Drives `chattervox bridge` over a
//           JSON-lines protocol and renders each chat room / DM as a TAB.
//           View menu: Dark/Light palette, font size, custom text/bg colors
//           (persisted via QSettings).
//

#pragma once

#include <QMainWindow>
#include <QByteArray>
#include <QVariantMap>
#include <QJsonObject>
#include <QJsonArray>
#include <QMap>
#include <QHash>
#include <QList>
#include <QSet>
#include <QColor>
#include <QDateTime>

class QTabWidget;
class KissTnc;
class MeshEngine;
namespace mesh25 { class Keystore; }
class QTextEdit;
class QFile;
class QLineEdit;
class QPushButton;
class QLabel;
#ifdef MESH25_DRILL
class ScenarioRunner;
#endif
class QActionGroup;
class WxService;
class QListWidget;
class QTreeWidget;
class QTreeWidgetItem;
class QTimer;
class QAction;
class QDialog;
class QTcpSocket;
class MailWindow;
class NetMapWindow;
class RemoteHead;
class CotBridge;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    // kissDevice: "kiss://host:port" or a serial path. Empty -> MESH25_KISS env
    // (default Direwolf TCP). Set by the mode def's chain args.
    explicit MainWindow(const QString &kissDevice = QString(), int baud = 9600,
                        QWidget *parent = nullptr);

protected:
    void closeEvent(QCloseEvent *event) override;   // clean shutdown
    // Type-anywhere (a letter goes straight to the message field) and
    // per-room Up/Down recall of sent messages, like a shell prompt.
    bool eventFilter(QObject *obj, QEvent *ev) override;

private slots:
    void onEngineEvent(const QString &type, const QVariantMap &data);   // engine -> GUI
    // Scripted-scenario drill: load a script, roll it, stop it. The runner
    // only ever sends lines written in the file (see ScenarioRunner).
    void setStationSsid();            // Station ▸ SSID… (base 24/7 vs mobile)
    void clearAllRooms();             // Shift+Ctrl+C: clear every room's view, no prompt
    void fitRosterWidth();            // size the Stations-on-Air panel to its content
#ifdef MESH25_DRILL
    void drillLog(const QString &text);   // drill output, file only — never the UI
    void performScripted(const QJsonObject &action);   // cue -> on-screen typing
    int  noticeDelayMs() const;                        // per-station human reaction beat
    void startTypingAfterPause();                      // reading pause, then keystrokes
    void typeNextChar();                               // one keystroke of the animation
    void loadScenario();
    void rollScenario();
    void stopScenario();
    bool loadStress(const QString &file);   // a scenario file with a "stress" block
    void startStress();
    void stopStress();
    void stressTick();
    void stressFinish();
    void stressLog(const QString &type, const QJsonObject &o);
#endif
    void sendCurrent();
    void promptJoinRoom();
    void promptNewDm();
    void onTabChanged(int index);
    void onTabCloseRequested(int index);
    // View menu
    void setThemeDark();
    void setThemeLight();
    void increaseFont();
    void decreaseFont();
    void chooseTextColor();
    void chooseBgColor();
    void resetColors();
    void setRoomColor();
    void clearRoomColor();
    void clearCurrentRoom();   // wipe the visible messages in the active room
    // Beacons
    void toggleBeacon(bool on);
    void openBeaconDialog();          // ONE dialog: text, intervals, startup, smart move
    void beaconNow();                 // send a single beacon right now
    void smartBeaconTick();           // move/park check (smart beaconing)
    void onRosterActivated();
    void ageRoster();
    void openMailbox();
    void composeMail();
    void requestParkedMail();         // ask a mailbox host for mail held for us
    void toggleParkHost(bool on);     // act as a mailbox host for other stations
    void openParkBox();               // open the Mail window's Park folder
    void openKeys();                  // key management: identity + known station keys
    void openPathfinder();
    void openTrace(const QString &target = QString());   // Network ▸ Traceroute…
    void openNetworkMap();                  // graph-only window (Network menu)
    void openMapView();                     // map-only window (main-view button)
    class NetMapWindow *createNetWindow(const QString &memKey);  // shared wiring
    void openRoutes();                // learned links + routes (route learning, step 1)
    void openRemoteAccess();          // Station ▸ Remote access… (phone head server)
    void openCluster();               // Station ▸ Cluster… (two rigs = one station)
    void openAtakDialog();            // Station ▸ ATAK / TAK devices… (local TAK server)
    void openHelp();                  // bilingual usage guide
    void openAbout();                 // bilingual about + ChatterVox credit
    void sendMesh(bool urgent = false);

private:
    // One rendered line of a conversation, kept so a theme/size change can
    // re-render the whole transcript with the new colors.
    struct Msg {
        QString who, text, meta;
        bool mine = false;
        bool system = false;
        // numbered chat: author address, sender's UTC day and number
        QString origin, day;
        int seq = 0;
        qint64 at = 0;          // when it was said (author's clock if known), ms UTC
        int state = 0;          // MsgNormal / MsgMissing / MsgLate / MsgLost / ...
        QString qid;            // a line of ours held in the outbox
    };
    enum { MsgNormal = 0, MsgMissing = 1, MsgLate = 2, MsgLost = 3, MsgWaiting = 4, MsgUnsent = 5 };
    // The active colour palette (preset + any custom overrides applied).
    struct Theme {
        QString winBg, panelBg, text, meta, sys, nameMine, nameOther,
                border, inputBg, tabBg, tabText, tabSelBg, btnBg, btnHover;
    };

    void handleEvent(const QString &type, const QJsonObject &o);
    void initBackend();              // create keystore + TNC + engine
    void sendCmd(const QJsonObject &cmd) { if (m_engine) engineCommand(cmd); }
    void engineCommand(const QJsonObject &cmd);
    void joinRoom(const QString &code);
    QTextEdit *ensureTab(const QString &key, const QString &display, bool closable);
    void appendMessage(const QString &channelKey, const QString &who,
                       const QString &text, const QString &meta, bool mine,
                       const QString &origin = QString(), const QString &day = QString(),
                       int seq = 0, qint64 at = 0);
    void appendSystem(const QString &channelKey, const QString &text);
    QString titleText() const;            // "Mesh25 — <callsign>  [<radio>]": ONE place builds the window title
    // numbered chat: a hole, a line that arrived late, a line given up on
    int  findSeq(const QString &channelKey, const QString &origin, const QString &day,
                 int seq, bool placeholderOnly) const;
    void showGap(const QString &channelKey, const QString &origin, const QString &day,
                 int seq, int beforeSeq);
    void showLate(const QString &channelKey, const Msg &m);
    void showLost(const QString &channelKey, const QString &origin, const QString &day, int seq);
    void showQrt(const QString &from, const QStringList &channels);
    void finishSignOff();
    void updatePaceHint();               // status line while the frequency is busy
    bool cancelLastWaiting();            // Esc on an empty input: take a held line back
    void markUnread(const QString &channelKey);
    QString activeChannelKey() const;
    QString roomDisplay(const QString &code) const;
    void setStatus(const QString &text, const QString &color);
    // KISS link banner: shown while the TNC is not connected, with Reconnect.
    class QFrame *m_kissBar = nullptr;
    class QLabel *m_kissLbl = nullptr;
    void showKissBar(bool down, const QString &detail = QString());
    class QTimer *m_kissHide = nullptr;    // the banner goes only after the link held 10 s
    bool m_kissManual = false;             // our own Reconnect: not a drop
    bool m_kissWaitRadio = false;          // port open again after a drop, radio not heard yet
    void kissRadioHeard();
    qint64 m_txFailNoted = 0;              // last "not sent" note (one per 20 s)                 // a frame came in: the radio is really there
    QList<qint64> m_kissDrops;             // when the link dropped (last 5 min shown)
    static QString verifyBadge(const QString &verification);

    // Theming / settings
    void setupMenu();
    void openDmTo(const QString &callsign); // open/focus a DM tab
    void upsertStation(const QString &callsign, const QString &comment,
                       const QString &grid, const QStringList &neighbors);
    void markHeard(const QString &call);   // any direct contact → roster/map
    void refreshRoster();                   // redraw list (labels + ages)
    void startBeaconIfEnabled();            // send start to bridge if enabled
    QString myGrid() const;                 // operator grid from user.json
    void pushNetMap();                      // feed the network map from m_stations
    MailWindow *mailbox();                  // lazily create the mail window
    Theme currentTheme() const;             // preset + overrides
    QString companionStyle() const;         // themed stylesheet for the Mail window
    void applyThemeToCompanions();          // push the current theme to the Mail window
    void showDocWindow(const QString &title, const QString &html);  // themed rich-text popup
    QString msgHtml(const Msg &m, const Theme &t) const;
    void applyTheme();                      // stylesheet + re-render all tabs
    void applyTabColors();                  // per-room tab text colour
    void renderChannel(const QString &key); // rebuild one tab from history
    void loadSettings();
    void saveSettings();
    void saveHistory();                     // persist chat transcripts to disk
    void loadHistory();                     // restore transcripts + tabs on launch
    void scheduleHistorySave();             // debounced save after new messages
    QString historyPath() const;
    int  uiSize() const;                    // derived sizes from m_fontSize
    int  metaSize() const;
    int  sysSize() const;

    // In-process engine stack (no external bridge process).
    mesh25::Keystore *m_ks     = nullptr;
    KissTnc          *m_tnc    = nullptr;
    MeshEngine       *m_engine = nullptr;
    QString           m_kissDevice;          // "kiss://host:port" or a serial path
    int               m_baud = 9600;
    int               m_ssid = 0;
    QTimer     *m_historySaveTimer = nullptr;   // debounce transcript saves

    QLabel      *m_status  = nullptr;
    QString      m_baseCall;                     // callsign without SSID (signing identity)
    // Scripted-typing state: the cue's text is typed into the real input box,
    // keystroke by keystroke, then sent through sendCurrent() — so a recording
    // shows an operator typing, exactly like a hand on the keyboard in a film.
#ifdef MESH25_DRILL
    QTimer      *m_typeTimer = nullptr;
    QString      m_typeText;                     // full line being "typed"
    int          m_typePos   = 0;
    ScenarioRunner *m_scenario      = nullptr;   // scripted drill runner
    QTimer      *m_stressTimer = nullptr;        // next auto-chatter line
    QFile       *m_stressFile  = nullptr;        // stress-<station>-<time>.log
    int          m_stressCount = 0;
    qint64       m_stressEnd   = 0;              // stop sending at (ms)
    bool         m_stressArmed = false;          // loaded, waiting for Shift+Ctrl+R
    int          m_stressMinutes = 10, m_stressMinS = 3, m_stressMaxS = 10, m_stressDrop = 0;
    QStringList  m_stressRooms;
#endif
    QLabel      *m_gpsLabel = nullptr;      // live position / source indicator
    void         updateGpsLabel();
    QTabWidget  *m_tabs    = nullptr;
    // Sent-message recall, per room: newest last. m_recallPos is the index
    // being shown (-1 = not recalling), m_recallDraft the text typed before
    // the first Up, restored when Down walks past the newest entry.
    QHash<QString, QStringList> m_sentHistory;
    int          m_recallPos = -1;
    QString      m_recallDraft;
    void         recall(int step);
    class QSplitter *m_split = nullptr;     // roster | tabs
    QLineEdit   *m_input   = nullptr;
    QPushButton *m_send    = nullptr;

    QMap<QString, QTextEdit*>  m_logs;        // channel key -> log widget
    QMap<QString, QString>     m_display;     // channel key -> plain tab label
    QMap<QString, QString>     m_roomLabels;  // on-air code -> friendly label
    QMap<QString, QList<Msg>>  m_history;     // channel key -> messages (for re-render)
    QMap<QString, QColor>      m_roomColors;  // channel key -> tab accent (e.g. EMERG red)
    QSet<QString>              m_defaultCodes;

    // View preferences (persisted)
    QString m_themeName = "Dark";   // "Dark" | "Light"
    int     m_fontSize  = 15;        // message body px
    QColor  m_customText;            // invalid = use palette default
    QColor  m_customBg;              // invalid = use palette default
    QActionGroup *m_themeGroup = nullptr;

    QString      m_lastStatusColor = "#4ade80";
    QString      m_me;

    // Stations-on-Air roster (beacon-driven) — a reachability TREE: direct
    // neighbours at the top, stations reachable *through* them nested under.
    struct Station { QString comment; QString grid; QStringList neighbors; QDateTime lastHeard;
                     bool qrt = false; QDateTime qrtAt; };
    // Grids learned through the net (engine "grid" events: a neighbour's
    // beacon report or gossip) for stations whose own beacon we never hear.
    QHash<QString, QString> m_reportedGrid;        // base call (upper) -> grid
    QVariantList m_mapObjects;                     // SAR objects from the engine (map + ATAK)
    QString knownGrid(const QString &call) const;  // own beacon grid, else reported
    // APRS interop (PLAN-aprs.md): guests heard on our frequency. The switch
    // persists; the APRS tab appears on the first packet heard; the stations
    // feed the map windows as guests (yellow diamonds), never the mesh.
    bool m_aprsOn = false;
    QHash<QString, QVariantMap> m_aprsStations;    // call -> lat/lon/comment/ms
    QTreeWidget *m_roster = nullptr;
    // DM tabs reached through a relay (Pathfinder / relayed message): replies
    // typed there go through that same relay, until the station is heard
    // sending us a direct DM.
    QHash<QString, QString> m_tabRelay;    // DM tab (callsign) -> relay
    void setTabRelay(const QString &call, const QString &via);
    // We know call hears US directly: the learned link us -> call is
    // confirmed (hearing call only proves call -> us; links can be one-way).
    bool directConfirmed(const QString &call) const;
    // We hear call directly (a direct link exists, confirmed or assumed) — used
    // to prefer a direct DM reply over a relay a cluster may have advertised.
    bool directReachable(const QString &call) const;
    // A DM line we sent: ⏳ / ✓ delivered / ↻ resent n/3 / ✗ not delivered.
    void setDmStatus(const QString &channel, const QString &day, int seq, const QString &status);
    void sendDmVia(const QString &target, const QString &via, const QString &text);
    bool drillActive() const;        // a scenario armed/running or a stress test: no auto beacons
    // The way to reach call for a DM, chosen each time: "" = direct, a relay,
    // or "*mesh" when nothing at all is known (flood, as Send via mesh did).
    QString bestPath(const QString &call) const;
    bool isRoomTab(const QString &key) const;
    void sendDmText(const QString &to, const QString &text);   // through bestPath()
    QStringList knownStations() const;          // direct + second hop (beacons)
    QSet<QString> m_joinedRooms;                // rooms we joined (not DMs)
    QSet<QString> m_oneWayNoted;           // tabs already told "heard, but not hearing us"
    QDialog     *m_routesDlg = nullptr;     // Network ▸ Learned routes
    QTreeWidget *m_routesTree = nullptr;
    QTreeWidget *m_linksTree = nullptr;
    void fillRoutes(const QVariantMap &d);
    QMap<QString, Station> m_stations;   // callsign -> last beacon
    QMap<QString, QSet<QString>> m_pathReach;  // relay -> targets discovered via Pathfinder
    QMap<QString, QString>       m_meshPending; // mesh-id -> dest, awaiting delivery ack
    QSet<QString> m_expanded;
    QSet<QString> m_collapsedByUser;   // closed by hand: keep it closed            // top-level callsigns currently expanded
    QTimer      *m_ageTimer = nullptr;   // refreshes "Xm ago" + expiry

    // Beacon settings (persisted)
    bool     m_beaconEnabled = false;
    bool     m_beaconUsedGps = false;    // did the active beacon start with a GPS fix?
    int      m_beaconInterval = 15;      // minutes
    QString  m_beaconText = "QRV";
    bool     m_beaconAtStart = false;    // fire one beacon when the mode comes up
    QAction *m_beaconToggleAction = nullptr;
    // Smart move beaconing (persisted): a beacon when the station has MOVED
    // m_beaconMoveM metres — but never more often than m_beaconMinS seconds
    // (at 100 km/h a 100 m rule alone would beacon every 3.6 s). Parked, the
    // classic interval still applies. In smart mode the GUI owns the schedule
    // (the GPS lives here); the engine's own beacon timer is kept OFF.
    bool     m_beaconSmart  = false;
    int      m_beaconMoveM  = 100;       // metres moved → beacon due
    int      m_beaconMinS   = 30;        // floor between move-beacons (seconds)
    QTimer  *m_smartBeacon  = nullptr;   // 5 s checker while smart mode is on
    qint64   m_lastBeaconMs = 0;         // when OUR last beacon went out
    double   m_lastBeaconLat = 0, m_lastBeaconLon = 0;
    bool     m_lastBeaconPosOk = false;  // last beacon carried a GPS position
    bool     m_ready = false;
    bool     m_signedOff = false;        // QRT went out: the next close is final
    int      m_flushTries = 0;
    QString  m_paceState = "normal";     // engine's view of the frequency
    int      m_waiting = 0;              // our lines held in the outbox
    bool     m_paceHinted = false;

    MailWindow *m_mail = nullptr;

    // Mail parking (store-and-forward). We can host mail for others, and we get
    // notified when a host is holding mail for us.
    bool     m_parkHostEnabled = false;      // are we acting as a mailbox host?
    QAction *m_parkHostAction = nullptr;
    QAction *m_requestParkAction = nullptr;
    QString  m_lastParkHost;                 // most recent station announcing mail for us
    // Keys window = key management (identity + known station keys).
    QDialog      *m_keysWin  = nullptr;
    class QTableWidget *m_keysTable = nullptr;
    class QLabel *m_keysMe  = nullptr;
    void populateKeys(const QJsonObject &o);

    // Pathfinder (relay discovery). Non-null only while the dialog is open.
    QDialog     *m_pathDialog = nullptr;
    QListWidget *m_pathList   = nullptr;
    QString      m_pathTarget;

    // Traceroute window. Non-null only while it is open.
    QDialog     *m_traceDialog = nullptr;
    QListWidget *m_traceList   = nullptr;
    void traceLine(const QString &text, const QString &color);

    // Remote head server (PLAN-socket-protocol.md phase 1): the Android app /
    // a bench websocat watches this station over LAN or WAN. Watch-only.
    RemoteHead  *m_remote = nullptr;
    // WX room service (PLAN-wx.md): EC/NOAA alerts posted into room WX
    // through the SAME path as the Send button — outbox, pacing, numbering.
    WxService   *m_wx = nullptr;
    QTimer      *m_remoteRoster = nullptr;      // debounce full-roster pushes
    QTimer      *m_remoteMail = nullptr;        // debounce mailbox pushes to heads
    void         remoteMailSyncSoon();          // the mailbox changed → push it (debounced)
    int          m_clusterBridged = 0;          // frames this instance put on air for the peer
    QLabel      *m_clusterStatusLbl = nullptr;  // live labels while the dialog is open
    QLabel      *m_clusterCountLbl  = nullptr;
    void         refreshClusterLabels();
    QJsonObject  remoteSnapshot();              // everything a head needs on connect (lazily opens the mailbox)
    QJsonArray   remoteStationsJson() const;    // roster + gossip-only stations
    void         remoteRosterSoon();            // roster changed → push it (debounced)

    // ATAK/TAK bridge: this station hosts a local TAK server (TLS); ATAK and
    // WinTAK devices on the LAN connect to it. Station ▸ ATAK / TAK devices…
    CotBridge   *m_cot = nullptr;
    void         feedCot();                     // push roster + own position to the bridge
    QString      atakInstructionsHtml() const;  // the per-device setup steps, with our LAN IP

    NetMapWindow *m_netmap = nullptr;   // graph-only window
    NetMapWindow *m_mapWin = nullptr;   // map-only window (SAR view)
    class RangeTestWindow *m_range = nullptr;   // Network ▸ Range test…
    class RawViewWindow *m_rawView = nullptr;   // Network ▸ Raw packets…
    // How loud each station arrives here (Direwolf modes): Network ▸ Audio levels…
    class AudioLevels *m_audio = nullptr;
    class QDialog     *m_audioDlg = nullptr;
    class QTreeWidget *m_audioTree = nullptr;
    class QLabel      *m_audioNote = nullptr;
    void openAudioLevels();
    void fillAudioLevels();
    class RangeTestWindow *rangeWindow();
    class RawViewWindow *rawViewWindow();

    // Live GPS from gpsd (localhost:2947) → precise beacon position for a
    // mobile station. Falls back to user.json grid when there's no fix.
    QTcpSocket *m_gpsd      = nullptr;
    QByteArray  m_gpsdBuf;
    double      m_gpsLat    = 0, m_gpsLon = 0;
    QDateTime   m_gpsFixTime;                 // when we last got a TPV fix
    void        connectGpsd();
    bool        gpsFixFresh() const;          // have a fix < 2 min old
    // Best position for THIS station: live GPS, else the profile's precise
    // lat/lon, else the grid-square centre. The map places home with this —
    // at the online caches' z17+ a grid-square centre is kilometres off.
    bool        myLatLon(double &lat, double &lon) const;
    // Precise sources only (GPS or profile lat/lon) — false means "grid only",
    // and the beacon then carries no field-5 position.
    bool        myPreciseLatLon(double &lat, double &lon) const;
};
