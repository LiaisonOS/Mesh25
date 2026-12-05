//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : Maidenhead grid <-> lat/lon + great-circle distance/bearing.
//           Header-only; used by the roster (distance) and the network map.
//

#pragma once

#include <QString>
#include <cmath>

namespace Geo {

// Decode a 4- or 6-character Maidenhead locator to the centre of its cell.
// Returns false if it isn't a valid locator.
inline bool gridToLatLon(const QString &grid, double &lat, double &lon)
{
    const QString g = grid.trimmed().toUpper();
    if (g.size() < 4) return false;
    if (g[0] < 'A' || g[0] > 'R' || g[1] < 'A' || g[1] > 'R') return false;
    if (!g[2].isDigit() || !g[3].isDigit()) return false;

    double lonv = (g[0].toLatin1() - 'A') * 20.0 - 180.0;
    double latv = (g[1].toLatin1() - 'A') * 10.0 - 90.0;
    lonv += (g[2].toLatin1() - '0') * 2.0;
    latv += (g[3].toLatin1() - '0') * 1.0;

    if (g.size() >= 6 && g[4].isLetter() && g[5].isLetter()) {
        lonv += (g[4].toLower().toLatin1() - 'a') * (2.0 / 24.0);
        latv += (g[5].toLower().toLatin1() - 'a') * (1.0 / 24.0);
        lonv += (2.0 / 24.0) / 2.0;    // centre of the sub-square
        latv += (1.0 / 24.0) / 2.0;
    } else {
        lonv += 1.0;                    // centre of the square
        latv += 0.5;
    }
    lat = latv; lon = lonv;
    return true;
}

// Encode lat/lon to a 6-character Maidenhead locator (~5 km cell → fine enough
// for a beacon, and much better than a hand-typed 4-char grid for a mobile).
inline QString latLonToGrid(double lat, double lon)
{
    double lo = lon + 180.0, la = lat + 90.0;
    QString g;
    g += QChar('A' + (int)(lo / 20.0));
    g += QChar('A' + (int)(la / 10.0));
    g += QChar('0' + (int)(std::fmod(lo, 20.0) / 2.0));
    g += QChar('0' + (int)(std::fmod(la, 10.0) / 1.0));
    g += QChar('a' + (int)(std::fmod(lo, 2.0) / (2.0 / 24.0)));
    g += QChar('a' + (int)(std::fmod(la, 1.0) / (1.0 / 24.0)));
    return g;
}

// A "position string" on the wire is either a Maidenhead grid or a precise
// "lat;lon" pair (SEMICOLON — the beacon's list fields are comma-joined, so a
// comma can never appear inside a value). 5 decimals ≈ 1 m.
inline QString posString(double lat, double lon)
{
    return QString("%1;%2").arg(lat, 0, 'f', 5).arg(lon, 0, 'f', 5);
}

// Decode a position string: "lat;lon" when precise, else a grid (cell centre).
inline bool posToLatLon(const QString &pos, double &lat, double &lon)
{
    const int k = pos.indexOf(';');
    if (k > 0) {
        bool okLa = false, okLo = false;
        const double la = pos.left(k).toDouble(&okLa);
        const double lo = pos.mid(k + 1).toDouble(&okLo);
        if (okLa && okLo && std::abs(la) <= 90.0 && std::abs(lo) <= 180.0) {
            // Exactly 0;0 is an unset profile or a cold GPS, not a QTH in the
            // Gulf of Guinea — refuse it so the caller falls back to the grid.
            if (la == 0.0 && lo == 0.0) return false;
            lat = la; lon = lo;
            return true;
        }
        return false;
    }
    return gridToLatLon(pos, lat, lon);
}

inline double distanceKm(double lat1, double lon1, double lat2, double lon2)
{
    const double R = 6371.0, d2r = M_PI / 180.0;
    const double dlat = (lat2 - lat1) * d2r, dlon = (lon2 - lon1) * d2r;
    const double a = std::sin(dlat / 2) * std::sin(dlat / 2) +
                     std::cos(lat1 * d2r) * std::cos(lat2 * d2r) *
                     std::sin(dlon / 2) * std::sin(dlon / 2);
    return R * 2 * std::atan2(std::sqrt(a), std::sqrt(1 - a));
}

inline double bearingDeg(double lat1, double lon1, double lat2, double lon2)
{
    const double d2r = M_PI / 180.0;
    const double y = std::sin((lon2 - lon1) * d2r) * std::cos(lat2 * d2r);
    const double x = std::cos(lat1 * d2r) * std::sin(lat2 * d2r) -
                     std::sin(lat1 * d2r) * std::cos(lat2 * d2r) *
                     std::cos((lon2 - lon1) * d2r);
    double b = std::atan2(y, x) / d2r;
    return std::fmod(b + 360.0, 360.0);
}

} // namespace Geo
