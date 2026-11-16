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

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName("Mesh25");
    app.setApplicationVersion("1.0");

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({"kiss", "KISS device: kiss://host:port or a serial path.", "device"});
    parser.addOption({"baud", "Serial baud rate (default 9600).", "baud", "9600"});
    parser.process(app);

    const QString kiss = parser.value("kiss");       // empty -> env/default in MainWindow
    const int     baud = parser.value("baud").toInt();

    MainWindow w(kiss, baud);
    w.show();
    return app.exec();
}
