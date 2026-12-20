//
// Mesh25 — main.cpp
// Author : Sylvain Deguire (VA2OPS)
// A native C++/Qt ham-radio mesh station. Self-contained: no Node, no bridge
// process. Reads the operator callsign from user.json. The KISS device comes
// from --kiss (set by the mode def), else MESH25_KISS, else Direwolf TCP:
//     Mesh25 --kiss /dev/et-kiss --baud 9600      (USB/BT KISS)
//     Mesh25 --kiss kiss://localhost:8001         (Direwolf TCP)
//
#include <QApplication>
#include <QCommandLineParser>
#include "MainWindow.h"
#include <QSocketNotifier>
#include <QSettings>
#include <QStandardPaths>
#include <QFile>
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

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setOrganizationName("liaisonos");
    app.setApplicationName("Mesh25");
    app.setApplicationVersion("1.2");

    // Bench facility: several instances on ONE PC without sharing settings,
    // token or history (the cluster bench runs four — test/bench-cluster.sh).
    // Field stations never set this; without it nothing changes.
    const QString inst = qEnvironmentVariable("MESH25_INSTANCE");
    if (!inst.isEmpty()) app.setApplicationName("Mesh25-" + inst);

    // One-time migration of saved settings (station SSID, window positions,
    // map options) into the lowercase "liaisonos" config folder — matching
    // /opt/liaisonos, ~/.config/liaisonos and user.json. Earlier builds wrote
    // to "LiaisonOS/<app>.conf" (capital) and, before that, to
    // "Unknown Organization/Mesh25.conf". Copy once so no station loses its
    // SSID; the old files are left in place and simply never read again.
    {
        QSettings neu;
        if (neu.allKeys().isEmpty()) {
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

    const QString kiss = parser.value("kiss");       // empty -> env/default in MainWindow
    const int     baud = parser.value("baud").toInt();

    MainWindow w(kiss, baud);
    w.show();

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
