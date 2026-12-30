//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : December 2026
// Purpose : Where THIS copy of Mesh25 keeps its own files.
//
//           One PC can run two independent meshes - one copy of Mesh25 per
//           radio, each on its own net. A copy started under a name
//           (MESH25_INSTANCE, set by the supervisor to the radio) keeps its
//           message history, message counters, map trails, map objects and
//           logs in its OWN folder, so two nets are never mixed.
//
//           A copy started WITHOUT a name behaves exactly as before: same
//           folders, same files, nothing moves.
//
//           Shared by every copy, on purpose: the operator keys (by callsign),
//           the map tile cache and the callsign database.
//
#pragma once

#include <QDir>
#include <QString>
#include <QtGlobal>

namespace mesh25 {

// The copy's name, cleaned so it is always a safe folder name. Empty = no name.
inline QString instanceName()
{
    const QString raw = qEnvironmentVariable("MESH25_INSTANCE");
    QString out;
    for (const QChar c : raw)
        if (c.isLetterOrNumber() || c == '-' || c == '_' || c == '.') out += c;
    return out;
}

// What to show the operator for this copy (the radio's name), else the name.
inline QString instanceLabel()
{
    const QString l = qEnvironmentVariable("MESH25_INSTANCE_LABEL").trimmed();
    return l.isEmpty() ? instanceName() : l;
}

inline QString shareRoot() { return QDir::homePath() + "/.local/share/liaisonos"; }

// The folders used before copies had names (and still used by an unnamed copy).
inline QString legacyDataDir() { return shareRoot() + "/mesh25"; }
inline QString legacyChatDir() { return shareRoot() + "/qtchattervox"; }

// The NET this copy works, when it is known: its frequency in kHz ("145050").
// The messages, map, counters and station settings belong to the NET, not to
// the radio: the same net worked from another radio finds everything again.
// Set at start (main.cpp): read from the radio when it has CAT, else told once
// by the operator. Empty = not known: the copy keeps its files by radio.
inline QString netName()
{
    const QString raw = qEnvironmentVariable("MESH25_NET");
    QString out;
    for (const QChar c : raw) if (c.isDigit()) out += c;
    return out;
}
inline QString netMhzText(const QString &khz)
{
    return khz.isEmpty() ? QString() : QString::number(khz.toDouble() / 1000.0, 'f', 3);
}

// The folder of one radio's own copy (how every named copy kept its files before).
inline QString radioDataDir(const QString &inst) { return shareRoot() + "/mesh25-" + inst; }

// This copy's folder for counters, trails, objects, state and logs.
inline QString dataDir()
{
    const QString n = instanceName();
    if (n.isEmpty()) return legacyDataDir();
    const QString net = netName();
    return net.isEmpty() ? radioDataDir(n) : shareRoot() + "/mesh25-net-" + net;
}

// Shared by every copy: the per-day message counters of a station (by its
// address), so two copies of ONE station never give the same number twice.
inline QString seqDir() { return shareRoot() + "/mesh25-seq"; }

// What the operator said about each radio without CAT: radio id -> net (kHz).
// The same file holds, under "_names", the NAME the operator gave to a net
// (optional): net (kHz) -> name.
inline QString netsFilePath() { return QDir::homePath() + "/.config/liaisonos/mesh25-nets.json"; }

// How a net is shown: its name when it has one ("Montreal SAR (433.150 MHz)"),
// else its frequency ("433.150 MHz").
inline QString netShown(const QString &khz, const QString &name)
{
    const QString f = netMhzText(khz) + " MHz";
    return name.trimmed().isEmpty() ? f : name.trimmed() + " (" + f + ")";
}

// This copy's folder for the message history.
inline QString chatDir()
{
    return instanceName().isEmpty() ? legacyChatDir() : dataDir();
}

} // namespace mesh25
