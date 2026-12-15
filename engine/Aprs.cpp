//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : December 2026
// Purpose : APRS decode/encode — see Aprs.h. The Mic-E tables follow the
//           APRS 1.01 spec chapter 10, cross-checked against BlueMap's
//           on-air-proven decoder and its captured TH-D7x packets.
//

#include "Aprs.h"

namespace mesh25 {

bool aprsLooksLike(const QByteArray &info)
{
    if (info.isEmpty()) return false;
    switch ((unsigned char) info.at(0)) {
    case '!': case '=': case '/': case '@':      // positions
    case '`': case '\'': case 0x1C: case 0x1D:   // Mic-E (current + old)
    case ':':                                    // message
    case '>':                                    // status
    case ';':                                    // object
        return true;
    default:
        return false;
    }
}

// ---- Mic-E ----------------------------------------------------------------

// One destination character: its lat digit (-1 = not a Mic-E char),
// plus the flag bit it carries ('0'-'9','L' = 0 side, 'P'-'Z' = 1 side).
static int miceDigit(QChar ch, bool *flag)
{
    const char c = ch.toLatin1();
    if (c >= '0' && c <= '9') { *flag = false; return c - '0'; }
    if (c == 'L')             { *flag = false; return 0; }      // ambiguity
    if (c >= 'P' && c <= 'Y') { *flag = true;  return c - 'P'; }
    if (c == 'Z')             { *flag = true;  return 0; }      // ambiguity
    if (c >= 'A' && c <= 'J') { *flag = false; return c - 'A'; } // custom msg
    if (c == 'K')             { *flag = false; return 0; }      // ambiguity
    return -1;
}

static AprsPos micePosition(const QString &destIn, const QByteArray &info)
{
    AprsPos r;
    // The destination may arrive as "TURY7Q" or "TURY7Q-0": the 6 letters are
    // the latitude, the SSID (if any) is path advice we don't use.
    const QString dest = destIn.section(QLatin1Char('-'), 0, 0).toUpper();
    if (dest.size() != 6 || info.size() < 9) return r;

    int d[6]; bool f[6];
    for (int i = 0; i < 6; ++i) {
        d[i] = miceDigit(dest.at(i), &f[i]);
        if (d[i] < 0) return r;                  // not a Mic-E destination
    }
    const bool north   = f[3];
    const bool lonOff  = f[4];
    const bool west    = f[5];
    double lat = (d[0] * 10 + d[1])
               + (d[2] * 10 + d[3] + (d[4] * 10 + d[5]) / 100.0) / 60.0;
    if (!north) lat = -lat;

    // Longitude: degrees/minutes/hundredths ride the first three info bytes.
    int ld = (unsigned char) info.at(1) - 28 + (lonOff ? 100 : 0);
    if (ld >= 180 && ld <= 189) ld -= 80;
    else if (ld >= 190 && ld <= 199) ld -= 190;
    int lm = (unsigned char) info.at(2) - 28;
    if (lm >= 60) lm -= 60;
    const int lh = (unsigned char) info.at(3) - 28;
    if (ld > 180 || lm > 59 || lh > 99 || ld < 0 || lm < 0 || lh < 0) return r;
    double lon = ld + (lm + lh / 100.0) / 60.0;
    if (west) lon = -lon;

    // Speed (knots) and course share the next three bytes.
    const int sp = (unsigned char) info.at(4) - 28;
    const int dc = (unsigned char) info.at(5) - 28;
    const int se = (unsigned char) info.at(6) - 28;
    if (sp >= 0 && dc >= 0 && se >= 0) {
        double speed  = sp * 10 + dc / 10;
        int    course = (dc % 10) * 100 + se;
        if (speed >= 800)  speed -= 800;
        if (course >= 400) course -= 400;
        if (speed >= 0 && speed < 800)   r.speedKn = speed;
        if (course >= 0 && course < 400) r.course  = course;
    }
    r.symbol = QLatin1Char(info.size() > 7 ? info.at(7) : '>');
    r.table  = QLatin1Char(info.size() > 8 ? info.at(8) : '/');
    // The rest is status text (possibly with a radio-model suffix byte —
    // shown as-is; control bytes dropped).
    QString st;
    for (int i = 9; i < info.size(); ++i) {
        const char c = info.at(i);
        if (c >= 0x20 && c != 0x7F) st.append(QLatin1Char(c));
    }
    r.comment = st.trimmed();
    r.lat = lat; r.lon = lon; r.mice = true; r.ok = true;
    return r;
}

// ---- standard / compressed positions ---------------------------------------

static bool parseLatLon(const QByteArray &s, AprsPos *r)
{
    // "DDMM.mmN?DDDMM.mmW?" — 19 bytes, symbol table and code in the '?'
    // slots. Ambiguity spaces read as zeros.
    if (s.size() < 19) return false;
    QByteArray t = s.left(19);
    for (int i = 0; i < 18; ++i) if (t[i] == ' ') t[i] = '0';
    bool ok1, ok2, ok3, ok4;
    const double latD = t.left(2).toDouble(&ok1);
    const double latM = t.mid(2, 5).toDouble(&ok2);
    const double lonD = t.mid(9, 3).toDouble(&ok3);
    const double lonM = t.mid(12, 5).toDouble(&ok4);
    const char ns = t.at(7), ew = t.at(17);
    if (!ok1 || !ok2 || !ok3 || !ok4) return false;
    if ((ns != 'N' && ns != 'S') || (ew != 'E' && ew != 'W')) return false;
    if (latD > 90 || latM >= 60 || lonD > 180 || lonM >= 60) return false;
    r->lat = (latD + latM / 60.0) * (ns == 'S' ? -1 : 1);
    r->lon = (lonD + lonM / 60.0) * (ew == 'W' ? -1 : 1);
    r->table  = QLatin1Char(t.at(8));
    r->symbol = QLatin1Char(t.at(18));
    return true;
}

static bool parseCompressed(const QByteArray &s, AprsPos *r)
{
    // "/YYYYXXXX$cst" — Base-91: 13 bytes from the symbol table id.
    if (s.size() < 13) return false;
    const char tbl = s.at(0);
    if (tbl != '/' && tbl != '\\' && !(tbl >= 'A' && tbl <= 'Z')
        && !(tbl >= 'a' && tbl <= 'j')) return false;
    qint64 la = 0, lo = 0;
    for (int i = 1; i <= 4; ++i) {
        const int v = (unsigned char) s.at(i) - 33;
        if (v < 0 || v > 90) return false;
        la = la * 91 + v;
    }
    for (int i = 5; i <= 8; ++i) {
        const int v = (unsigned char) s.at(i) - 33;
        if (v < 0 || v > 90) return false;
        lo = lo * 91 + v;
    }
    r->lat = 90.0 - la / 380926.0;
    r->lon = -180.0 + lo / 190463.0;
    r->table  = QLatin1Char(tbl);
    r->symbol = QLatin1Char(s.at(9));
    return true;
}

AprsPos aprsPosition(const QString &dest, const QByteArray &info)
{
    AprsPos r;
    if (info.isEmpty()) return r;
    const unsigned char dti = (unsigned char) info.at(0);

    if (dti == '`' || dti == '\'' || dti == 0x1C || dti == 0x1D)
        return micePosition(dest, info);

    if (dti != '!' && dti != '=' && dti != '/' && dti != '@') return r;
    // '/' and '@' carry a 7-byte timestamp before the position.
    QByteArray body = info.mid((dti == '/' || dti == '@') ? 8 : 1);
    if (body.isEmpty()) return r;

    if (body.at(0) >= '0' && body.at(0) <= '9') {        // uncompressed
        if (!parseLatLon(body, &r)) return r;
        r.comment = QString::fromLatin1(body.mid(19)).trimmed();
    } else {                                             // compressed Base-91
        if (!parseCompressed(body, &r)) return r;
        r.comment = QString::fromLatin1(body.mid(13)).trimmed();
    }
    r.ok = true;
    return r;
}

// ---- messages ---------------------------------------------------------------

AprsMsg aprsMessage(const QByteArray &info)
{
    AprsMsg m;
    // ":ADDRESSEE:text{id" — addressee padded to exactly 9 characters.
    if (info.size() < 11 || info.at(0) != ':' || info.at(10) != ':') return m;
    m.addressee = QString::fromLatin1(info.mid(1, 9)).trimmed().toUpper();
    if (m.addressee.isEmpty()) return m;
    QString text = QString::fromLatin1(info.mid(11));
    m.bulletin = m.addressee.startsWith(QLatin1String("BLN"))
              || m.addressee.startsWith(QLatin1String("NWS"));

    // acks/rejects: the whole text is "ack<id>" / "rej<id>", no { }. Kenwood
    // Reply-Ack variants append '}' (and sometimes a piggyback id after it):
    // "ack01}" / "ack01}AB" — the id we must match stops at the brace.
    auto tailId = [](const QString &t, const char *kw) {
        if (!t.startsWith(QLatin1String(kw)) || t.size() <= 3 || t.size() > 11)
            return QString();
        QString id = t.mid(3);
        const int brace = id.indexOf(QLatin1Char('}'));
        if (brace >= 0) id = id.left(brace);
        return id;
    };
    const QString ackId = tailId(text, "ack");
    const QString rejId = tailId(text, "rej");
    if (!ackId.isEmpty()) { m.isAck = true; m.id = ackId; m.ok = true; return m; }
    if (!rejId.isEmpty()) { m.isRej = true; m.id = rejId; m.ok = true; return m; }

    const int brace = text.lastIndexOf(QLatin1Char('{'));
    if (brace >= 0 && text.size() - brace - 1 >= 1 && text.size() - brace - 1 <= 5) {
        m.id = text.mid(brace + 1);
        text = text.left(brace);
    }
    m.text = text;
    m.ok = !m.text.isEmpty();
    return m;
}

QByteArray aprsMakeMessage(const QString &addressee, const QString &text,
                           const QString &id)
{
    QByteArray a = addressee.toUpper().toLatin1().left(9);
    while (a.size() < 9) a.append(' ');
    QByteArray t = text.toLatin1();
    t.replace('{', '(').replace('~', '-').replace('|', '/');  // reserved chars
    QByteArray out = ':' + a + ':' + t.left(67);
    if (!id.isEmpty()) out += '{' + id.toLatin1().left(5);
    return out;
}

QByteArray aprsMakeAck(const QString &addressee, const QString &id)
{
    QByteArray a = addressee.toUpper().toLatin1().left(9);
    while (a.size() < 9) a.append(' ');
    return ':' + a + ":ack" + id.toLatin1().left(5);
}

} // namespace mesh25
