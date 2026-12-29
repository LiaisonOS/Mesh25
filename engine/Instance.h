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

// This copy's folder for counters, trails, objects, state and logs.
inline QString dataDir()
{
    const QString n = instanceName();
    return n.isEmpty() ? legacyDataDir() : shareRoot() + "/mesh25-" + n;
}

// This copy's folder for the message history.
inline QString chatDir()
{
    return instanceName().isEmpty() ? legacyChatDir() : dataDir();
}

} // namespace mesh25
