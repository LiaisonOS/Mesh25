//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : December 2026
// Purpose : WGS84 <-> UTM conversion (Transverse Mercator, Snyder/USGS
//           series) for the map's SAR kilometre grid. Good to centimetres
//           within a zone — far beyond what drawing a grid needs.
//

#pragma once

#include <QChar>
#include <cmath>
#include <algorithm>

namespace mesh25 {

struct UtmPt { double e = 0, n = 0; };

namespace utmdetail {
inline constexpr double kA  = 6378137.0;              // WGS84 semi-major axis
inline constexpr double kF  = 1.0 / 298.257223563;    // flattening
inline constexpr double kE2 = kF * (2.0 - kF);        // first eccentricity²
inline constexpr double kEp2 = kE2 / (1.0 - kE2);     // second eccentricity²
inline constexpr double kK0 = 0.9996;                 // UTM scale factor
inline double centralMeridian(int zone)               // radians
{ return ((zone - 1) * 6.0 - 180.0 + 3.0) * M_PI / 180.0; }
}

// The UTM zone a longitude falls in (1..60).
inline int utmZone(double lon)
{
    const int z = (int)std::floor((lon + 180.0) / 6.0) + 1;
    return std::max(1, std::min(60, z));
}

// MGRS latitude band letter (C..X, no I/O). Valid for -80..84.
inline QChar utmBand(double lat)
{
    static const char bands[] = "CDEFGHJKLMNPQRSTUVWX";
    int i = (int)std::floor((lat + 80.0) / 8.0);
    i = std::max(0, std::min(19, i));
    return QChar::fromLatin1(bands[i]);
}

// lat/lon (degrees) -> UTM easting/northing (metres) in the GIVEN zone.
// "south": add the 10,000,000 m false northing of the southern hemisphere.
inline UtmPt utmFromLatLon(double lat, double lon, int zone, bool south)
{
    using namespace utmdetail;
    const double phi = lat * M_PI / 180.0;
    const double lam = lon * M_PI / 180.0;
    const double sp = std::sin(phi), cp = std::cos(phi), tp = std::tan(phi);
    const double N = kA / std::sqrt(1.0 - kE2 * sp * sp);
    const double T = tp * tp;
    const double C = kEp2 * cp * cp;
    const double A = cp * (lam - centralMeridian(zone));
    const double e2 = kE2, e4 = e2 * e2, e6 = e4 * e2;
    const double M = kA * ((1 - e2 / 4 - 3 * e4 / 64 - 5 * e6 / 256) * phi
                   - (3 * e2 / 8 + 3 * e4 / 32 + 45 * e6 / 1024) * std::sin(2 * phi)
                   + (15 * e4 / 256 + 45 * e6 / 1024) * std::sin(4 * phi)
                   - (35 * e6 / 3072) * std::sin(6 * phi));
    const double A2 = A * A, A3 = A2 * A, A4 = A3 * A, A5 = A4 * A, A6 = A5 * A;
    UtmPt r;
    r.e = kK0 * N * (A + (1 - T + C) * A3 / 6
                   + (5 - 18 * T + T * T + 72 * C - 58 * kEp2) * A5 / 120) + 500000.0;
    r.n = kK0 * (M + N * tp * (A2 / 2 + (5 - T + 9 * C + 4 * C * C) * A4 / 24
                   + (61 - 58 * T + T * T + 600 * C - 330 * kEp2) * A6 / 720));
    if (south) r.n += 10000000.0;
    return r;
}

// UTM easting/northing (metres) in a zone -> lat/lon (degrees).
inline void utmToLatLon(double e, double n, int zone, bool south,
                        double *lat, double *lon)
{
    using namespace utmdetail;
    const double x = e - 500000.0;
    const double y = south ? n - 10000000.0 : n;
    const double e2 = kE2, e4 = e2 * e2, e6 = e4 * e2;
    const double M = y / kK0;
    const double mu = M / (kA * (1 - e2 / 4 - 3 * e4 / 64 - 5 * e6 / 256));
    const double se = std::sqrt(1 - e2);
    const double e1 = (1 - se) / (1 + se);
    const double e1_2 = e1 * e1, e1_3 = e1_2 * e1, e1_4 = e1_3 * e1;
    const double phi1 = mu
        + (3 * e1 / 2 - 27 * e1_3 / 32) * std::sin(2 * mu)
        + (21 * e1_2 / 16 - 55 * e1_4 / 32) * std::sin(4 * mu)
        + (151 * e1_3 / 96) * std::sin(6 * mu)
        + (1097 * e1_4 / 512) * std::sin(8 * mu);
    const double sp = std::sin(phi1), cp = std::cos(phi1), tp = std::tan(phi1);
    const double C1 = kEp2 * cp * cp;
    const double T1 = tp * tp;
    const double N1 = kA / std::sqrt(1 - e2 * sp * sp);
    const double R1 = kA * (1 - e2) / std::pow(1 - e2 * sp * sp, 1.5);
    const double D = x / (N1 * kK0);
    const double D2 = D * D, D3 = D2 * D, D4 = D3 * D, D5 = D4 * D, D6 = D5 * D;
    const double phi = phi1 - (N1 * tp / R1) * (D2 / 2
        - (5 + 3 * T1 + 10 * C1 - 4 * C1 * C1 - 9 * kEp2) * D4 / 24
        + (61 + 90 * T1 + 298 * C1 + 45 * T1 * T1 - 252 * kEp2 - 3 * C1 * C1) * D6 / 720);
    const double lam = centralMeridian(zone) + (D - (1 + 2 * T1 + C1) * D3 / 6
        + (5 - 2 * C1 + 28 * T1 - 3 * C1 * C1 + 8 * kEp2 + 24 * T1 * T1) * D5 / 120) / cp;
    *lat = phi * 180.0 / M_PI;
    *lon = lam * 180.0 / M_PI;
}

} // namespace mesh25
