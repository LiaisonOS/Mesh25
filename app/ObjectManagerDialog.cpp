//
// Author : Sylvain Deguire (VA2OPS)
//
#include "ObjectManagerDialog.h"
#include "Theme.h"

#include <QBuffer>
#include <QColorDialog>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QStandardPaths>
#include <QUuid>
#include <QVBoxLayout>

using namespace mesh25;

// ─── where the desktop station keeps its library ──────────────────────────────
QString ObjectManagerDialog::catalogPath()
{
    return QDir::homePath() + "/.local/share/liaisonos/mesh25/objects-catalog.json";
}

// ─── one generated icon ────────────────────────────────────────────────────────
// A rounded tile in the category color with a short label: consistent, needs no
// artwork, and reads at marker size. Custom PNG-per-type can come later.
QImage ObjectManagerDialog::glyph(const QString &label, const QColor &bg, int sz)
{
    QImage img(sz, sz, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::TextAntialiasing);
    p.setPen(QPen(bg.darker(170), qMax(1, sz / 24)));
    p.setBrush(bg);
    const qreal m = sz / 24.0;
    p.drawRoundedRect(QRectF(m, m, sz - 2 * m, sz - 2 * m), sz / 6.0, sz / 6.0);
    // Dark text on light tiles, white on dark ones.
    const qreal lum = 0.299 * bg.redF() + 0.587 * bg.greenF() + 0.114 * bg.blueF();
    p.setPen(lum > 0.62 ? QColor("#20262b") : QColor(Qt::white));
    QFont f = p.font();
    f.setBold(true);
    int px = int(sz * 0.42);
    f.setPixelSize(px);
    p.setFont(f);
    while (px > 8 && QFontMetrics(f).horizontalAdvance(label) > sz - int(6 * m)) {
        f.setPixelSize(--px);
        p.setFont(f);
    }
    p.drawText(QRectF(0, 0, sz, sz), Qt::AlignCenter, label);
    p.end();
    return img;
}

// ─── a minimal STORE-only zip writer ───────────────────────────────────────────
// PNGs are already compressed, so stored entries are fine — and it keeps the
// iconset export free of any external zip tool.
namespace {

quint32 crc32of(const QByteArray &data)
{
    static quint32 table[256];
    static bool init = false;
    if (!init) {
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    quint32 c = 0xFFFFFFFFu;
    for (const char b : data) c = table[(c ^ quint8(b)) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

class ZipWriter
{
public:
    explicit ZipWriter(const QString &path) : m_f(path)
    {
        m_ok = m_f.open(QIODevice::WriteOnly | QIODevice::Truncate);
        const QDateTime now = QDateTime::currentDateTime();
        m_dosTime = quint16((now.time().hour() << 11) | (now.time().minute() << 5)
                            | (now.time().second() / 2));
        m_dosDate = quint16(((now.date().year() - 1980) << 9) | (now.date().month() << 5)
                            | now.date().day());
    }
    bool ok() const { return m_ok; }
    QString errorString() const { return m_f.errorString(); }

    void add(const QString &name, const QByteArray &data)
    {
        if (!m_ok) return;
        const QByteArray n = name.toUtf8();
        const quint32 crc = crc32of(data);
        const quint32 off = quint32(m_f.pos());
        QByteArray local;
        QDataStream s(&local, QIODevice::WriteOnly);
        s.setByteOrder(QDataStream::LittleEndian);
        s << quint32(0x04034b50) << quint16(20) << quint16(0) << quint16(0)
          << m_dosTime << m_dosDate << crc
          << quint32(data.size()) << quint32(data.size())
          << quint16(n.size()) << quint16(0);
        m_f.write(local); m_f.write(n); m_f.write(data);

        QDataStream c(&m_central, QIODevice::Append);
        c.setByteOrder(QDataStream::LittleEndian);
        c << quint32(0x02014b50) << quint16(20) << quint16(20) << quint16(0) << quint16(0)
          << m_dosTime << m_dosDate << crc
          << quint32(data.size()) << quint32(data.size())
          << quint16(n.size()) << quint16(0) << quint16(0)
          << quint16(0) << quint16(0) << quint32(0) << off;
        m_central.append(n);
        ++m_count;
    }

    bool finish()
    {
        if (!m_ok) return false;
        const quint32 cdOff = quint32(m_f.pos());
        m_f.write(m_central);
        QByteArray end;
        QDataStream s(&end, QIODevice::WriteOnly);
        s.setByteOrder(QDataStream::LittleEndian);
        s << quint32(0x06054b50) << quint16(0) << quint16(0)
          << quint16(m_count) << quint16(m_count)
          << quint32(m_central.size()) << cdOff << quint16(0);
        m_f.write(end);
        return m_f.flush();
    }

private:
    QFile m_f;
    QByteArray m_central;
    quint16 m_count = 0, m_dosTime = 0, m_dosDate = 0;
    bool m_ok = false;
};

} // namespace

// ─── the dialog ────────────────────────────────────────────────────────────────
ObjectManagerDialog::ObjectManagerDialog(QWidget *parent) : QDialog(parent)
{
    setWindowTitle("SAR Object Library");
    m_cat = sarLoadCatalog(catalogPath());

    // Dark theme frames no inputs — every dialog styles its own.
    setStyleSheet("QLineEdit, QListWidget { border: 1px solid #888; border-radius: 3px;"
                  " padding: 2px; }"
                  " QLineEdit:focus, QListWidget:focus { border: 1px solid " + Mesh25Theme::accent() + "; }");

    auto *lay = new QVBoxLayout(this);

    auto *info = new QLabel(
        "Every organization defines the object list that suits its needs. Saving the first\n"
        "change makes this YOUR library (a new id is minted once and then never changes —\n"
        "ATAK icons are keyed on it). Export both files and email them to the team:\n"
        "the .json for their Mesh25 stations, the .zip for their ATAK devices.");
    info->setWordWrap(true);
    lay->addWidget(info);

    auto *orgRow = new QHBoxLayout;
    orgRow->addWidget(new QLabel("Organization:"));
    m_org = new QLineEdit(m_cat.organization);
    m_org->setMaxLength(32);
    connect(m_org, &QLineEdit::textEdited, this, [this]{ m_dirty = true; });
    orgRow->addWidget(m_org, 1);
    m_uuid = new QLabel;
    m_uuid->setStyleSheet("color: #888; font-size: 10px;");
    orgRow->addWidget(m_uuid);
    lay->addLayout(orgRow);

    auto *cols = new QHBoxLayout;
    auto column = [](const QString &title, QListWidget *&list) {
        auto *v = new QVBoxLayout;
        v->addWidget(new QLabel(title));
        list = new QListWidget;
        v->addWidget(list, 1);
        return v;
    };
    auto *catCol = column("Categories", m_catList);
    auto *catBtns = new QHBoxLayout;
    auto addBtn = [](QHBoxLayout *row, const QString &text) {
        auto *b = new QPushButton(text);
        row->addWidget(b);
        return b;
    };
    QPushButton *cAdd = addBtn(catBtns, "➕"), *cRen = addBtn(catBtns, "✏"),
                *cCol = addBtn(catBtns, "🎨"), *cDel = addBtn(catBtns, "🗑");
    cAdd->setToolTip("Add a category");   cRen->setToolTip("Rename");
    cCol->setToolTip("Category colour");  cDel->setToolTip("Remove (and its types)");
    catCol->addLayout(catBtns);
    cols->addLayout(catCol, 1);

    auto *typCol = column("Object types", m_typeList);
    auto *typBtns = new QHBoxLayout;
    QPushButton *tAdd = addBtn(typBtns, "➕"), *tRen = addBtn(typBtns, "✏"),
                *tLbl = addBtn(typBtns, "🔤"), *tDel = addBtn(typBtns, "🗑");
    tAdd->setToolTip("Add a type");  tRen->setToolTip("Rename");
    tLbl->setToolTip("Short label drawn on the icon");  tDel->setToolTip("Remove");
    typCol->addLayout(typBtns);
    cols->addLayout(typCol, 1);

    auto *prevCol = new QVBoxLayout;
    prevCol->addWidget(new QLabel("Icon"));
    m_preview = new QLabel;
    m_preview->setFixedSize(64, 64);
    m_preview->setAlignment(Qt::AlignCenter);
    prevCol->addWidget(m_preview);
    prevCol->addStretch(1);
    cols->addLayout(prevCol);
    lay->addLayout(cols, 1);

    auto *files = new QHBoxLayout;
    QPushButton *imp   = addBtn(files, "Import…");
    QPushButton *expJ  = addBtn(files, "Export catalog (.json)…");
    QPushButton *expZ  = addBtn(files, "Export ATAK iconset (.zip)…");
    QPushButton *reset = addBtn(files, "Reset to built-in");
    files->addStretch(1);
    QPushButton *save  = addBtn(files, "Save");
    QPushButton *close = addBtn(files, "Close");
    save->setDefault(true);
    lay->addLayout(files);

    // ---- wiring ----
    connect(m_catList, &QListWidget::currentRowChanged, this, [this]{ rebuildTypes(); });
    connect(m_typeList, &QListWidget::currentRowChanged, this, [this]{ updatePreview(); });

    connect(cAdd, &QPushButton::clicked, this, [this]{
        const QString n = QInputDialog::getText(this, "Add category", "Category name:").trimmed();
        if (n.isEmpty()) return;
        m_cat.categories << SarCategory{ n, QStringLiteral("#90A4AE"), {} };
        m_dirty = true;
        rebuildCategories(m_cat.categories.size() - 1);
    });
    connect(cRen, &QPushButton::clicked, this, [this]{
        const int i = curCat();
        if (i < 0) return;
        const QString n = QInputDialog::getText(this, "Rename category", "Category name:",
                                                QLineEdit::Normal, m_cat.categories[i].name).trimmed();
        if (n.isEmpty()) return;
        m_cat.categories[i].name = n;
        m_dirty = true;
        rebuildCategories(i);
    });
    connect(cCol, &QPushButton::clicked, this, [this]{
        const int i = curCat();
        if (i < 0) return;
        const QColor c = QColorDialog::getColor(QColor(m_cat.categories[i].color), this,
                                                "Category colour");
        if (!c.isValid()) return;
        m_cat.categories[i].color = c.name();
        m_dirty = true;
        rebuildCategories(i);
    });
    connect(cDel, &QPushButton::clicked, this, [this]{
        const int i = curCat();
        if (i < 0) return;
        if (QMessageBox::question(this, "Remove category",
                "Remove \"" + m_cat.categories[i].name + "\" and all its types?")
            != QMessageBox::Yes) return;
        m_cat.categories.remove(i);
        m_dirty = true;
        rebuildCategories(qMax(0, i - 1));
    });

    connect(tAdd, &QPushButton::clicked, this, [this]{
        const int i = curCat();
        if (i < 0) return;
        const QString n = QInputDialog::getText(this, "Add type", "Object type:").trimmed();
        if (n.isEmpty()) return;
        m_cat.categories[i].types << SarType{ n, sarGlyphLabel(n) };
        m_dirty = true;
        rebuildTypes(m_cat.categories[i].types.size() - 1);
    });
    connect(tRen, &QPushButton::clicked, this, [this]{
        const int i = curCat(), j = m_typeList->currentRow();
        if (i < 0 || j < 0 || j >= m_cat.categories[i].types.size()) return;
        SarType &t = m_cat.categories[i].types[j];
        const QString n = QInputDialog::getText(this, "Rename type", "Object type:",
                                                QLineEdit::Normal, t.name).trimmed();
        if (n.isEmpty()) return;
        t.name = n;
        t.label = sarGlyphLabel(n);
        m_dirty = true;
        rebuildTypes(j);
    });
    connect(tLbl, &QPushButton::clicked, this, [this]{
        const int i = curCat(), j = m_typeList->currentRow();
        if (i < 0 || j < 0 || j >= m_cat.categories[i].types.size()) return;
        SarType &t = m_cat.categories[i].types[j];
        const QString n = QInputDialog::getText(this, "Icon label",
                "Short text drawn on the icon (1–4 characters):",
                QLineEdit::Normal, t.label).trimmed().toUpper().left(4);
        if (n.isEmpty()) return;
        t.label = n;
        m_dirty = true;
        rebuildTypes(j);
    });
    connect(tDel, &QPushButton::clicked, this, [this]{
        const int i = curCat(), j = m_typeList->currentRow();
        if (i < 0 || j < 0 || j >= m_cat.categories[i].types.size()) return;
        m_cat.categories[i].types.remove(j);
        m_dirty = true;
        rebuildTypes(qMax(0, j - 1));
    });

    connect(save,  &QPushButton::clicked, this, [this]{ saveNow(); });
    connect(imp,   &QPushButton::clicked, this, &ObjectManagerDialog::importCatalog);
    connect(expJ,  &QPushButton::clicked, this, &ObjectManagerDialog::exportCatalog);
    connect(expZ,  &QPushButton::clicked, this, &ObjectManagerDialog::exportIconset);
    connect(reset, &QPushButton::clicked, this, &ObjectManagerDialog::resetToDefault);
    connect(close, &QPushButton::clicked, this, [this]{
        if (m_dirty && QMessageBox::question(this, "Unsaved changes",
                "Save the object library before closing?") == QMessageBox::Yes)
            if (!saveNow()) return;
        accept();
    });

    rebuildCategories();
    resize(640, 440);
}

int ObjectManagerDialog::curCat() const
{
    const int i = m_catList->currentRow();
    return (i >= 0 && i < m_cat.categories.size()) ? i : -1;
}

void ObjectManagerDialog::rebuildCategories(int selectRow)
{
    m_uuid->setText(m_cat.custom ? ("id " + m_cat.uuid.left(8) + "…")
                                 : QStringLiteral("built-in default"));
    m_catList->clear();
    for (const SarCategory &c : m_cat.categories) {
        auto *it = new QListWidgetItem(c.name);
        QPixmap sw(14, 14);
        sw.fill(QColor(c.color));
        it->setIcon(QIcon(sw));
        m_catList->addItem(it);
    }
    if (m_catList->count())
        m_catList->setCurrentRow(qBound(0, selectRow, m_catList->count() - 1));
    rebuildTypes();
}

void ObjectManagerDialog::rebuildTypes(int selectRow)
{
    m_typeList->clear();
    const int i = curCat();
    if (i >= 0) {
        const SarCategory &c = m_cat.categories[i];
        for (const SarType &t : c.types) {
            auto *it = new QListWidgetItem(t.name + "   (" + t.label + ")");
            it->setIcon(QIcon(QPixmap::fromImage(glyph(t.label, QColor(c.color), 24))));
            m_typeList->addItem(it);
        }
        if (m_typeList->count())
            m_typeList->setCurrentRow(qBound(0, selectRow, m_typeList->count() - 1));
    }
    updatePreview();
}

void ObjectManagerDialog::updatePreview()
{
    const int i = curCat(), j = m_typeList->currentRow();
    if (i < 0 || j < 0 || j >= m_cat.categories[i].types.size()) {
        m_preview->clear();
        return;
    }
    m_preview->setPixmap(QPixmap::fromImage(
        glyph(m_cat.categories[i].types[j].label, QColor(m_cat.categories[i].color), 56)));
}

bool ObjectManagerDialog::saveNow()
{
    if (m_cat.categories.isEmpty()) {
        QMessageBox::warning(this, "Object library", "The library needs at least one category.");
        return false;
    }
    m_cat.organization = m_org->text().trimmed();
    if (m_cat.organization.isEmpty()) m_cat.organization = QStringLiteral("Mesh25");
    if (!m_cat.custom) {
        // First customization: this becomes the organization's OWN library.
        // The uuid is minted here ONCE — ATAK icons are keyed on it forever.
        m_cat.uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        m_cat.custom = true;
    }
    QString err;
    if (!sarSaveCatalog(m_cat, catalogPath(), &err)) {
        QMessageBox::critical(this, "Object library", "Could not save the library:\n" + err);
        return false;
    }
    m_dirty = false;
    m_uuid->setText("id " + m_cat.uuid.left(8) + "…");
    return true;
}

void ObjectManagerDialog::exportCatalog()
{
    if ((m_dirty || !m_cat.custom) && !saveNow()) return;   // the file is what travels
    const QString suggest = QDir::homePath() + "/mesh25-objects-"
                            + sarToken(m_cat.organization).toLower() + ".json";
    const QString dest = QFileDialog::getSaveFileName(this, "Export object library", suggest,
                                                      "Mesh25 object library (*.json)");
    if (dest.isEmpty()) return;
    QFile::remove(dest);
    if (!QFile::copy(catalogPath(), dest)) {
        QMessageBox::critical(this, "Export", "Could not write\n" + dest);
        return;
    }
    QMessageBox::information(this, "Export",
        "Library exported.\n\nEmail this .json to the team: on a desktop station import it "
        "here, on an Android station use the Import button in the station app.");
}

void ObjectManagerDialog::importCatalog()
{
    const QString src = QFileDialog::getOpenFileName(this, "Import object library",
                            QDir::homePath(), "Mesh25 object library (*.json)");
    if (src.isEmpty()) return;
    const SarCatalogData c = sarLoadCatalog(src);
    if (!c.custom) {
        QMessageBox::critical(this, "Import", "Not a valid Mesh25 object library:\n" + src);
        return;
    }
    QString err;
    if (!sarSaveCatalog(c, catalogPath(), &err)) {
        QMessageBox::critical(this, "Import", "Could not install the library:\n" + err);
        return;
    }
    m_cat = c;
    m_dirty = false;
    m_org->setText(m_cat.organization);
    rebuildCategories();
    int n = 0;
    for (const SarCategory &sc : m_cat.categories) n += sc.types.size();
    QMessageBox::information(this, "Import",
        QString("Imported \"%1\" — %2 categories, %3 types.")
            .arg(m_cat.organization).arg(m_cat.categories.size()).arg(n));
}

void ObjectManagerDialog::exportIconset()
{
    if (m_dirty && !saveNow()) return;      // icon paths need the saved (frozen) uuid
    const QString suggest = QDir::homePath() + "/mesh25-sar-iconset-"
                            + sarToken(m_cat.organization).toLower() + ".zip";
    const QString dest = QFileDialog::getSaveFileName(this, "Export ATAK iconset", suggest,
                                                      "ATAK iconset (*.zip)");
    if (dest.isEmpty()) return;

    ZipWriter zip(dest);
    if (!zip.ok()) {
        QMessageBox::critical(this, "Iconset", "Could not write\n" + dest
                                               + "\n" + zip.errorString());
        return;
    }
    // iconset.xml at the zip root: bare filenames (folders only organize groups).
    QString xml = "<iconset version=\"2\" name=\"" + m_cat.organization.toHtmlEscaped()
                + " SAR\" skipResize=\"false\" uid=\"" + m_cat.uuid + "\">\n";
    int count = 0;
    for (const SarCategory &c : m_cat.categories) {
        const QString group = sarToken(c.name);
        for (const SarType &t : c.types) {
            const QString file = sarIconFile(c.name, t.name);
            QByteArray png;
            QBuffer buf(&png);
            buf.open(QIODevice::WriteOnly);
            glyph(t.label, QColor(c.color), 48).save(&buf, "PNG");
            zip.add(group + "/" + file, png);
            xml += "  <icon name=\"" + file + "\" type2525b=\"a-u-G\"/>\n";
            ++count;
        }
    }
    xml += "</iconset>\n";
    zip.add(QStringLiteral("iconset.xml"), xml.toUtf8());
    if (!zip.finish()) {
        QMessageBox::critical(this, "Iconset", "Writing the zip failed:\n" + dest);
        return;
    }
    QMessageBox::information(this, "Iconset",
        QString("Iconset written — %1 icons.\n\nEmail the .zip to the team; on each device: "
                "save the attachment, then ATAK ☰ → Import → Local SD → pick the zip. "
                "\"%2 SAR\" appears in the marker palette.")
            .arg(count).arg(m_cat.organization));
}

void ObjectManagerDialog::resetToDefault()
{
    if (QMessageBox::question(this, "Reset",
            "Discard the custom library and return to the built-in default?")
        != QMessageBox::Yes) return;
    QFile::remove(catalogPath());
    m_cat = sarDefaultCatalog();
    m_dirty = false;
    m_org->setText(m_cat.organization);
    rebuildCategories();
}
