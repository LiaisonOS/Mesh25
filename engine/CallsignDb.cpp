//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : Offline callsign lookup for Mesh25 (see CallsignDb.h).
//

#include "CallsignDb.h"

#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QStringList>

// Candidate locations for the data files (first existing wins). Mirrors where
// et-logger / the emcomm-tools API keep them.
static QString findData(const QString &name)
{
    const QString home = QDir::homePath();
    const QStringList dirs = {
        "/opt/emcomm-tools-api/data",
        home + "/emcomm-tools/downloads",
        home + "/.local/share/emcomm-tools/data",
        "/opt/emcomm-tools/data",
        "/usr/share/emcomm-tools/data",
    };
    for (const QString &d : dirs) {
        const QString p = d + "/" + name;
        if (QFileInfo::exists(p)) return p;
    }
    return QString();
}

CallsignDb::CallsignDb()
{
    m_usFile  = findData("license.csv");
    m_caFile  = findData("license-ca.csv");
    m_zipFile = findData("zip2geo.csv");
}

QString CallsignDb::baseCall(const QString &c)
{
    return c.split('-').first().trimmed().toUpper();
}

QString CallsignDb::firstField(const QByteArray &line)
{
    const int bar = line.indexOf('|');
    const QByteArray k = (bar < 0) ? line : line.left(bar);
    return QString::fromUtf8(k).trimmed().toUpper();
}

// Binary search a SORTED, '|'-delimited, callsign-first text file for an exact
// callsign. lo/hi are byte offsets; we keep them aligned to line starts.
bool CallsignDb::findLine(const QString &file, const QString &callUpper, QByteArray &lineOut) const
{
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const qint64 size = f.size();
    qint64 lo = 0, hi = size;

    while (lo < hi) {
        qint64 mid = lo + (hi - lo) / 2;
        f.seek(mid);
        if (mid > 0) f.readLine();              // discard partial line → align to next
        const qint64 lineStart = f.pos();
        if (lineStart >= hi) { hi = mid; continue; }
        const QByteArray line = f.readLine();
        if (line.isEmpty()) { hi = mid; continue; }
        if (firstField(line) < callUpper)
            lo = f.pos();                        // start of the following line
        else
            hi = lineStart;                      // this line's start
    }

    // lo is the lower_bound line start; read it (and a couple more) and compare.
    f.seek(lo);
    for (int i = 0; i < 3; ++i) {
        const QByteArray line = f.readLine();
        if (line.isEmpty()) break;
        const QString key = firstField(line);
        if (key == callUpper) { lineOut = line; return true; }
        if (key > callUpper) break;
    }
    return false;
}

void CallsignDb::loadZip() const
{
    m_zipLoaded = true;
    if (m_zipFile.isEmpty()) return;
    QFile f(m_zipFile);
    if (!f.open(QIODevice::ReadOnly)) return;
    while (!f.atEnd()) {
        const QByteArray line = f.readLine();
        const QList<QByteArray> p = line.trimmed().split('|');
        if (p.size() >= 3) {
            bool a = false, b = false;
            const double la = p[1].toDouble(&a), lo = p[2].toDouble(&b);
            if (a && b) m_zip.insert(QString::fromUtf8(p[0]), qMakePair(la, lo));
        }
    }
}

bool CallsignDb::zipToGeo(const QString &zip, double &lat, double &lon) const
{
    if (!m_zipLoaded) loadZip();
    auto it = m_zip.constFind(zip.trimmed());
    if (it == m_zip.constEnd()) return false;
    lat = it->first; lon = it->second;
    return true;
}

CallsignInfo CallsignDb::lookup(const QString &callsign) const
{
    CallsignInfo info;
    info.callsign = baseCall(callsign);
    if (info.callsign.isEmpty()) return info;

    // Canadian prefixes (VA/VE/VO/VY/VX…) → try the CA file first: it carries the
    // city + real lat/lon, whereas the US+CA-merged license.csv stores Canadians
    // in US format (no coords). US calls → license.csv first.
    const QChar c1 = info.callsign.size() > 1 ? info.callsign[1] : QChar();
    const bool caFirst = info.callsign.startsWith('V') && QString("ABCDEFGOXY").contains(c1);

    QByteArray line;
    bool isCa = false;
    bool got = false;
    const QString first  = caFirst ? m_caFile : m_usFile;
    const QString second = caFirst ? m_usFile : m_caFile;
    if (!first.isEmpty() && findLine(first, info.callsign, line)) { isCa = caFirst; got = true; }
    else if (!second.isEmpty() && findLine(second, info.callsign, line)) { isCa = !caFirst; got = true; }
    if (!got) return info;   // not found

    const QList<QByteArray> f = line.trimmed().split('|');
    auto fld = [&](int i) { return (i < f.size()) ? QString::fromUtf8(f[i]).trimmed() : QString(); };

    info.found = true;
    if (isCa) {
        // CALL|FIRST|CITY|POSTAL|PROV|LAT|LON
        info.name = fld(1);
        const QString city = fld(2), prov = fld(4);
        info.location = city.isEmpty() ? prov : (prov.isEmpty() ? city : city + ", " + prov);
        bool a = false, b = false;
        const double la = fld(5).toDouble(&a), lo = fld(6).toDouble(&b);
        if (a && b && (la != 0.0 || lo != 0.0)) { info.hasPos = true; info.lat = la; info.lon = lo; }
    } else {
        // CALL|FIRST|LAST|ZIP|STATE
        const QString first = fld(1), last = fld(2);
        info.name = (first + " " + last).trimmed();
        const QString zip = fld(3), state = fld(4);
        info.location = state;
        double la = 0, lo = 0;
        if (!zip.isEmpty() && zipToGeo(zip, la, lo)) { info.hasPos = true; info.lat = la; info.lon = lo; }
    }
    return info;
}
