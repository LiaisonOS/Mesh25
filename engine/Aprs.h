//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : December 2026
// Purpose : APRS interop — decode the APRS packets an HT puts on OUR
//           frequency (Mic-E, standard and compressed positions, messages)
//           and build the few frames we answer with (message, ack).
//           Ported from the proven BlueMap decoder (~/src/Bluemap,
//           APRS.cs / MicEEncoder.cs), validated against its captured
//           Kenwood packets. Pure functions, no state: the engine decides
//           what to do with the result.
//

#pragma once

#include <QByteArray>
#include <QString>
#include <QChar>

namespace mesh25 {

struct AprsPos {
    bool    ok = false;
    double  lat = 0, lon = 0;
    QChar   table = QLatin1Char('/');     // symbol table id
    QChar   symbol = QLatin1Char('>');    // symbol code
    QString comment;                      // comment / Mic-E status text
    double  speedKn = -1;                 // knots; -1 = not given
    int     course = -1;                  // degrees; -1 = not given
    bool    mice = false;
};

struct AprsMsg {
    bool    ok = false;
    QString addressee;                    // trimmed, upper case
    QString text;
    QString id;                           // "" = unnumbered (no ack expected)
    bool    isAck = false;                // text was "ack<id>"
    bool    isRej = false;                // text was "rej<id>"
    bool    bulletin = false;             // BLN* / NWS* — never acked
};

// Could this info field be APRS at all? (Called only after the Mesh25
// packet parse failed — cheap first-byte gate.)
bool aprsLooksLike(const QByteArray &info);

// Position from any of the formats an HT sends: Mic-E (lat hides in the
// AX.25 DESTINATION letters — pass dest as decoded, with or without SSID),
// standard !=/@ and the compressed Base-91 variant.
AprsPos aprsPosition(const QString &dest, const QByteArray &info);

// ":ADDRESSEE:text{id" — messages, acks, rejects, bulletins.
AprsMsg aprsMessage(const QByteArray &info);

// Info fields we transmit (dest/tocall is the engine's business).
QByteArray aprsMakeMessage(const QString &addressee, const QString &text,
                           const QString &id);
QByteArray aprsMakeAck(const QString &addressee, const QString &id);

} // namespace mesh25
