//
// Mesh25 — TileSourcesDialog.cpp
// Author : Sylvain Deguire (VA2OPS)
// Purpose: Global map-provider editor for the shared LiaisonOS tile cache
//          (see TileSourcesDialog.h).
//
#include "TileSourcesDialog.h"
#include "Theme.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QTreeWidget>
#include <QLineEdit>
#include <QSpinBox>
#include <QCheckBox>
#include <QPushButton>
#include <QDialogButtonBox>
#include <QLabel>
#include <QFileInfo>
#include <QMessageBox>
#include <QRegularExpression>

TileSourcesDialog::TileSourcesDialog(MapTiles *tiles, QWidget *parent)
    : QDialog(parent), m_tiles(tiles), m_sources(tiles->cacheSources())
{
    setWindowTitle("Map providers — shared with every LiaisonOS app");
    resize(680, 440);
    // The app themes don't give QLineEdit a visible frame, so on the Dark
    // theme an empty field disappears until it has focus. Explicit border in
    // both themes, LiaisonOS orange when focused.
    setStyleSheet("QLineEdit, QSpinBox { border: 1px solid #888888; border-radius: 3px;"
                  "                      padding: 2px 4px; min-height: 1.2em; }"
                  "QLineEdit:focus, QSpinBox:focus { border: 1px solid " + Mesh25Theme::accent() + "; }"
                  "QLineEdit:disabled, QSpinBox:disabled { border: 1px solid #555555; }");

    auto *lay = new QVBoxLayout(this);
    auto *note = new QLabel(
        "These providers (and their API keys) are saved in the shared config "
        "<tt>~/.config/liaisonos/tile-sources.json</tt> — YAAC uses the same file.", this);
    note->setWordWrap(true);
    lay->addWidget(note);

    m_list = new QTreeWidget(this);
    m_list->setRootIsDecorated(false);
    m_list->setHeaderLabels({ "On", "Name", "Zoom", "API key", "Cache file" });
    lay->addWidget(m_list, 1);

    auto *form = new QFormLayout;
    form->addRow("Name:",        m_name   = new QLineEdit(this));
    m_name->setPlaceholderText("provider name, e.g. Thunderforest");
    form->addRow("URL template:", m_url   = new QLineEdit(this));
    m_url->setPlaceholderText("https://…/{z}/{x}/{y}.png — {api_key} where the key goes");
    form->addRow("API key:",     m_key    = new QLineEdit(this));
    m_key->setPlaceholderText("paste the key here — NOT in the URL (needed only when the URL has {api_key})");
    form->addRow("Attribution:", m_attrib = new QLineEdit(this));
    m_attrib->setPlaceholderText("© Provider / OSM contributors — shown on the map");
    auto *zrow = new QHBoxLayout;
    zrow->addWidget(m_minZ = new QSpinBox(this));
    zrow->addWidget(new QLabel("to", this));
    zrow->addWidget(m_maxZ = new QSpinBox(this));
    zrow->addStretch(1);
    zrow->addWidget(m_on = new QCheckBox("Enabled", this));
    m_minZ->setRange(0, 22);
    m_maxZ->setRange(0, 22);
    form->addRow("Zoom:", zrow);
    lay->addLayout(form);

    auto *bb = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    QPushButton *add = bb->addButton("Add", QDialogButtonBox::ActionRole);
    QPushButton *del = bb->addButton("Remove", QDialogButtonBox::ActionRole);
    lay->addWidget(bb);

    connect(m_list, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem *cur, QTreeWidgetItem *) {
                applyFields();                       // keep edits when switching rows
                showSource(cur ? m_list->indexOfTopLevelItem(cur) : -1);
            });
    connect(add, &QPushButton::clicked, this, &TileSourcesDialog::addSource);
    connect(del, &QPushButton::clicked, this, &TileSourcesDialog::removeSource);
    connect(bb,  &QDialogButtonBox::accepted, this, &TileSourcesDialog::save);
    connect(bb,  &QDialogButtonBox::rejected, this, &QDialog::reject);

    fillList();
}

void TileSourcesDialog::fillList(const QString &keepName)
{
    m_row = -1;
    m_list->clear();
    for (const MapTiles::CacheSource &s : m_sources) {
        auto *it = new QTreeWidgetItem(m_list, {
            s.enabled ? "✔" : "—",
            s.name,
            QString("%1-%2").arg(s.minZ).arg(s.maxZ),
            s.urlTemplate.contains("{api_key}") ? (s.apiKey.isEmpty() ? "NEEDED" : "set") : "",
            QFileInfo(s.file).fileName() });
        if (s.name == keepName) m_list->setCurrentItem(it);
    }
    for (int i = 0; i < m_list->columnCount(); ++i) m_list->resizeColumnToContents(i);
    if (!m_list->currentItem() && m_list->topLevelItemCount() > 0)
        m_list->setCurrentItem(m_list->topLevelItem(0));
}

void TileSourcesDialog::showSource(int row)
{
    m_row = row;
    const bool ok = row >= 0 && row < m_sources.size();
    const MapTiles::CacheSource s = ok ? m_sources.at(row) : MapTiles::CacheSource();
    m_name->setText(s.name);
    m_url->setText(s.urlTemplate);
    m_key->setText(s.apiKey);
    m_attrib->setText(s.attribution);
    m_minZ->setValue(s.minZ);
    m_maxZ->setValue(s.maxZ);
    m_on->setChecked(s.enabled);
    for (QWidget *w : QList<QWidget *>{ m_name, m_url, m_key, m_attrib, m_minZ, m_maxZ, m_on })
        w->setEnabled(ok);
}

void TileSourcesDialog::applyFields()
{
    if (m_row < 0 || m_row >= m_sources.size()) return;
    MapTiles::CacheSource &s = m_sources[m_row];
    if (!m_name->text().trimmed().isEmpty()) s.name = m_name->text().trimmed();
    s.urlTemplate = m_url->text().trimmed();
    s.apiKey      = m_key->text().trimmed();
    s.attribution = m_attrib->text().trimmed();
    s.minZ        = m_minZ->value();
    s.maxZ        = qMax(m_maxZ->value(), s.minZ);
    s.enabled     = m_on->isChecked();
}

void TileSourcesDialog::addSource()
{
    applyFields();
    MapTiles::CacheSource s;
    s.name = "New provider";
    // The cache file is derived from the name on save; give it a placeholder
    // so QFileInfo has something to take a name from.
    s.file = MapTiles::cacheDir() + "/NewProvider.db";
    m_sources.append(s);
    fillList(s.name);
}

void TileSourcesDialog::removeSource()
{
    if (m_row < 0 || m_row >= m_sources.size()) return;
    const MapTiles::CacheSource s = m_sources.at(m_row);
    const QString why = QFileInfo::exists(s.file)
        ? "\n\nIts cache file stays on disk (tiles are never thrown away):\n" + s.file
        : "";
    if (QMessageBox::question(this, "Remove provider",
            "Remove \"" + s.name + "\" from the list?" + why) != QMessageBox::Yes)
        return;
    m_sources.removeAt(m_row);
    m_row = -1;
    fillList();
}

void TileSourcesDialog::save()
{
    applyFields();
    // A provider added here gets its cache file named after it.
    for (MapTiles::CacheSource &s : m_sources)
        if (QFileInfo(s.file).fileName() == "NewProvider.db" && s.name != "New provider") {
            QString base = s.name;
            base.remove(QRegularExpression("[^A-Za-z0-9_-]"));
            if (!base.isEmpty()) s.file = MapTiles::cacheDir() + "/" + base + ".db";
        }
    if (!m_tiles->saveSources(m_sources)) {
        QMessageBox::warning(this, "Map providers",
                             "Could not write ~/.config/liaisonos/tile-sources.json");
        return;
    }
    accept();
}
