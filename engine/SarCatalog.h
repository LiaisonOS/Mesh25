//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : December 2026
// Purpose : SAR evidence catalog — the categories and object types an operator
//           can place on the map. Ships with the LiaisonSAR (YAAC plugin) list
//           as the built-in default; an organization customizes it with the
//           desktop Object Library manager, which writes objects-catalog.json.
//           That file is what travels (by email) to the other Mesh25 stations,
//           and what the ATAK iconset zip is generated from. The uuid is minted
//           ONCE when a custom library is first saved: ATAK keys every marker
//           icon on "uuid/group/file.png", so it must never change afterwards.
//           Header-only: shared by the desktop dialogs, the Android QML and
//           both CoT bridges. The RF wire never carries the catalog — objects
//           travel as plain category/type strings, so mixed nets still work.
//
#pragma once
#include <QString>
#include <QStringList>
#include <QVector>
#include <QVariantList>
#include <QVariantMap>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>

namespace mesh25 {

struct SarType     { QString name; QString label; };           // label: short glyph text
struct SarCategory { QString name; QString color; QVector<SarType> types; };
struct SarCatalogData {
    QString organization;
    QString uuid;                        // frozen at first save — icon paths depend on it
    QVector<SarCategory> categories;
    bool custom = false;                 // true when loaded from a file
};

// Short label drawn on a generated icon: initials of a multi-word name
// ("Foot Step" → FS), else the first three letters ("Glove" → GLO).
inline QString sarGlyphLabel(const QString &typeName)
{
    const QStringList words = typeName.simplified().split(' ', Qt::SkipEmptyParts);
    QString l;
    if (words.size() >= 2) {
        for (const QString &w : words) { l += w.at(0); if (l.size() >= 3) break; }
    } else if (!words.isEmpty()) {
        l = words.first().left(3);
    }
    return l.toUpper();
}

// File/folder-safe token: "Fire / Smoking" → "Fire_Smoking".
inline QString sarToken(const QString &s)
{
    QString t;
    bool sep = false;
    for (const QChar c : s.trimmed()) {
        if (c.isLetterOrNumber()) { t += c; sep = false; }
        else if (!t.isEmpty() && !sep) { t += '_'; sep = true; }
    }
    while (t.endsWith('_')) t.chop(1);
    return t.isEmpty() ? QStringLiteral("x") : t;
}

// The icon FILENAME is unique across the whole set (iconset.xml lists bare
// filenames, no folders), so it carries the category too.
inline QString sarIconFile(const QString &cat, const QString &typ)
{
    return sarToken(cat).toLower() + "_" + sarToken(typ).toLower() + ".png";
}

// Built-in default: the YAAC LiaisonSAR catalog, with a FIXED uuid shared by
// every unmodified install (identical content → same icons everywhere).
inline const SarCatalogData &sarDefaultCatalog()
{
    static const SarCatalogData def = []{
        SarCatalogData c;
        c.organization = QStringLiteral("LiaisonSAR");
        c.uuid = QStringLiteral("8f3a2c1e-25d1-4e8e-9b7a-5a11a25e0001");
        const struct { const char *name; const char *color; const char *types; } cats[] = {
            { "Clothing",          "#E57373", "Glove,Mits,Hat,Toque,Scarf,Shoes,T-Shirt,Shirt,"
                                              "Pants,Underwear,Jacket,Coat,Hoodie" },
            { "Fire / Smoking",    "#FF8A50", "Cigarette,Matches,Lighter" },
            { "Food / Drink",      "#FFD54F", "Food,Cup,Bottle,Water Canteen,Pots" },
            { "Shelter / Camping", "#81C784", "Camp,Firecamp,Sleeping Bag,Camping Mattress" },
            { "Traces / Signs",    "#BA68C8", "Foot Step,Blood,Chopped Woods" },
            { "Tools / Equipment", "#64B5F6", "Tools,Axe,Hatchet,Keys" },
            { "Bags / Containers", "#A1887F", "Bag,Backpack" },
            { "Custom",            "#90A4AE", "Other" },
        };
        for (const auto &k : cats) {
            SarCategory sc;
            sc.name  = QString::fromUtf8(k.name);
            sc.color = QString::fromUtf8(k.color);
            const QStringList ts = QString::fromUtf8(k.types).split(',');
            for (const QString &t : ts) sc.types << SarType{ t, sarGlyphLabel(t) };
            c.categories << sc;
        }
        return c;
    }();
    return def;
}

// Load a catalog file; anything missing or unreadable falls back to the
// built-in default (callers can tell by .custom).
inline SarCatalogData sarLoadCatalog(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return sarDefaultCatalog();
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    SarCatalogData c;
    c.organization = o.value(QStringLiteral("organization")).toString().trimmed();
    c.uuid         = o.value(QStringLiteral("uuid")).toString().trimmed();
    for (const QJsonValue &cv : o.value(QStringLiteral("categories")).toArray()) {
        const QJsonObject co = cv.toObject();
        SarCategory sc;
        sc.name  = co.value(QStringLiteral("name")).toString().trimmed();
        sc.color = co.value(QStringLiteral("color")).toString().trimmed();
        if (sc.color.isEmpty()) sc.color = QStringLiteral("#90A4AE");
        for (const QJsonValue &tv : co.value(QStringLiteral("types")).toArray()) {
            SarType t;
            if (tv.isObject()) {
                t.name  = tv.toObject().value(QStringLiteral("name")).toString().trimmed();
                t.label = tv.toObject().value(QStringLiteral("label")).toString().trimmed();
            } else {
                t.name = tv.toString().trimmed();
            }
            if (t.label.isEmpty()) t.label = sarGlyphLabel(t.name);
            if (!t.name.isEmpty()) sc.types << t;
        }
        if (!sc.name.isEmpty() && !sc.types.isEmpty()) c.categories << sc;
    }
    if (c.uuid.isEmpty() || c.categories.isEmpty()) return sarDefaultCatalog();
    c.custom = true;
    return c;
}

inline bool sarSaveCatalog(const SarCatalogData &c, const QString &path, QString *err)
{
    QJsonArray cats;
    for (const SarCategory &sc : c.categories) {
        QJsonArray types;
        for (const SarType &t : sc.types)
            types << QJsonObject{ { QStringLiteral("name"), t.name },
                                  { QStringLiteral("label"), t.label } };
        cats << QJsonObject{ { QStringLiteral("name"),  sc.name },
                             { QStringLiteral("color"), sc.color },
                             { QStringLiteral("types"), types } };
    }
    const QJsonObject o{ { QStringLiteral("organization"), c.organization },
                         { QStringLiteral("uuid"),         c.uuid },
                         { QStringLiteral("categories"),   cats } };
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (err) *err = f.errorString() + " — " + path;
        return false;
    }
    f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    return true;
}

// The catalog as a QVariantList for QML: [{name, color, types: [names]}, ...]
// (types stay a plain string list — the Android form consumes it that way).
inline QVariantList sarCatalogVariant(const SarCatalogData &c)
{
    QVariantList l;
    for (const SarCategory &sc : c.categories) {
        QStringList names;
        for (const SarType &t : sc.types) names << t.name;
        l << QVariantMap{ { QStringLiteral("name"),  sc.name },
                          { QStringLiteral("color"), sc.color },
                          { QStringLiteral("types"), names } };
    }
    return l;
}

// ATAK usericon path "uuid/Group/file.png" for a catalog entry; empty when the
// category/type pair is not in this catalog (then no usericon is sent and ATAK
// falls back to the CoT type's generic symbol).
inline QString sarIconPath(const SarCatalogData &c, const QString &cat, const QString &typ)
{
    for (const SarCategory &sc : c.categories) {
        if (sc.name.compare(cat, Qt::CaseInsensitive) != 0) continue;
        for (const SarType &t : sc.types)
            if (t.name.compare(typ, Qt::CaseInsensitive) == 0)
                return c.uuid + "/" + sarToken(sc.name) + "/" + sarIconFile(sc.name, t.name);
    }
    return QString();
}

// Reverse: an inbound marker's iconsetpath → our category/type, true only when
// it points into THIS catalog (uuid matches and the filename is known).
inline bool sarFromIconPath(const SarCatalogData &c, const QString &iconsetpath,
                            QString *cat, QString *typ)
{
    const QStringList p = iconsetpath.split('/');
    if (p.size() < 2 || p.first() != c.uuid) return false;
    const QString file = p.last().toLower();
    for (const SarCategory &sc : c.categories)
        for (const SarType &t : sc.types)
            if (sarIconFile(sc.name, t.name) == file) {
                *cat = sc.name; *typ = t.name;
                return true;
            }
    return false;
}

} // namespace mesh25
