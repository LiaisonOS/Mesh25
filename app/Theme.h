#pragma once
//
// Mesh25 — Theme.h
// Author : Sylvain Deguire (VA2OPS)
// Colours that follow the LiaisonOS theme the operator picked in the Theme
// Selector (user.json "theme" -> dashboard-<theme>.qss "accent=/bg=/mid="
// marker, the single source of truth shared with QtDashboard).
//
// Mesh25's visible palette is a GREEN family (buttons #1f8f4a / hover #27a85a /
// bright #4ade80) plus a legacy orange accent (#FFA500). themed()/accent()/mid()
// map those onto the active theme so the app actually looks themed. Read ONCE
// and cached — Mesh25 is relaunched per mode, so a theme change lands on the
// next start. Truly-semantic colours (red = error, blue = other station) stay.
//
#include <QString>
#include <QFile>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace Mesh25Theme {
namespace detail {

struct Shades { QString accent = "#FFA500", bg = "#2a3310", mid = "#56691a"; };

inline const Shades &shades()
{
    static Shades s;
    static bool done = false;
    if (done) return s;
    done = true;
    QString theme = QStringLiteral("olive");
    QFile uj(QDir::homePath() + "/.config/liaisonos/user.json");
    if (uj.open(QIODevice::ReadOnly)) {
        const QString t = QJsonDocument::fromJson(uj.readAll())
                              .object().value(QStringLiteral("theme")).toString();
        if (!t.isEmpty()) theme = t.toLower();
        uj.close();
    }
    QFile q("/opt/liaisonos/conf/themes/dashboard-" + theme + ".qss");
    if (q.open(QIODevice::ReadOnly)) {
        const QString c = QString::fromUtf8(q.readAll());
        q.close();
        const QRegularExpressionMatch m = QRegularExpression(
            QStringLiteral("accent=(#[0-9a-fA-F]{6})\\s+bg=(#[0-9a-fA-F]{6})"
                           "\\s+mid=(#[0-9a-fA-F]{6})")).match(c);
        if (m.hasMatch()) { s.accent = m.captured(1); s.bg = m.captured(2); s.mid = m.captured(3); }
    }
    return s;
}

}  // namespace detail

inline QString accent() { return detail::shades().accent; }
inline QString mid()    { return detail::shades().mid; }
inline QString bg()     { return detail::shades().bg; }

// Map Mesh25's authored palette onto the active theme, at runtime. The source
// keeps the original hex literals (so QStringLiteral / QColor / concat contexts
// stay valid); this recolours the resulting string.
inline QString themed(QString css)
{
    const detail::Shades &s = detail::shades();
    css.replace(QLatin1String("#FFA500"), s.accent);   // legacy orange accent
    css.replace(QLatin1String("#4ade80"), s.accent);   // bright green
    css.replace(QLatin1String("#27a85a"), s.accent);   // hover / accent green
    css.replace(QLatin1String("#7ee787"), s.accent);   // light green
    css.replace(QLatin1String("#1f8f4a"), s.mid);      // button / selection green
    return css;
}

}  // namespace Mesh25Theme
