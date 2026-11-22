//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : Mesh25 OFFLINE callsign lookup — reads LiaisonOS's own license
//           database (the same files et-logger/et-predict use) so a node on the
//           Network Map can show the operator's name with no internet, no QRZ.
//
//           Data (whichever exists, searched in order):
//             US : license.csv      CALL|FIRST|LAST|ZIP|STATE          (+ zip2geo.csv → lat/lon)
//             CA : license-ca.csv   CALL|FIRST|CITY|POSTAL|PROV|LAT|LON (lat/lon inline)
//           Both files are SORTED by callsign, so we binary-search the file on
//           disk — no 50 MB load, no background service.
//

#pragma once

#include <QString>
#include <QHash>
#include <QPair>

struct CallsignInfo {
    bool    found = false;
    QString callsign;    // base call, uppercased
    QString name;        // "First Last" (US) / "First" (CA) — best effort
    QString location;    // "City, STATE" / "City, PROV" — best effort
    bool    hasPos = false;
    double  lat = 0.0, lon = 0.0;
};

class CallsignDb
{
public:
    CallsignDb();                         // locates the data files
    bool available() const { return !m_usFile.isEmpty() || !m_caFile.isEmpty(); }
    CallsignInfo lookup(const QString &callsign) const;

private:
    static QString baseCall(const QString &c);     // strip SSID, upper
    static QString firstField(const QByteArray &line);
    // lower_bound byte offset of the first line whose key >= target (line-aligned)
    bool findLine(const QString &file, const QString &callUpper, QByteArray &lineOut) const;
    bool zipToGeo(const QString &zip, double &lat, double &lon) const;
    void loadZip() const;

    QString m_usFile, m_caFile, m_zipFile;
    mutable QHash<QString, QPair<double, double>> m_zip;
    mutable bool m_zipLoaded = false;
};
