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
