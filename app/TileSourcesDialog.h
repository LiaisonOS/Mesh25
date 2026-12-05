//
// Mesh25 — TileSourcesDialog.h
// Author : Sylvain Deguire (VA2OPS)
// Purpose: Edit the GLOBAL map providers of the shared LiaisonOS tile cache
//          (~/.config/liaisonos/tile-sources.json): name, URL template, API
//          key, attribution, zoom range, enabled — the same file the YAAC
//          plugin uses, so a key entered here works everywhere.
//
#pragma once

#include <QDialog>
#include <QList>
#include "MapTiles.h"

class QTreeWidget;
class QTreeWidgetItem;
class QLineEdit;
class QSpinBox;
class QCheckBox;

class TileSourcesDialog : public QDialog
{
    Q_OBJECT
public:
    explicit TileSourcesDialog(MapTiles *tiles, QWidget *parent = nullptr);

private:
    void fillList(const QString &keepName = QString());
    void showSource(int row);          // row of m_sources -> the edit fields
    void applyFields();                // edit fields -> current row
    void addSource();
    void removeSource();
    void save();

    MapTiles                       *m_tiles;
    QList<MapTiles::CacheSource>    m_sources;
    int                             m_row = -1;

    QTreeWidget *m_list   = nullptr;
    QLineEdit   *m_name   = nullptr;
    QLineEdit   *m_url    = nullptr;
    QLineEdit   *m_key    = nullptr;
    QLineEdit   *m_attrib = nullptr;
    QSpinBox    *m_minZ   = nullptr;
    QSpinBox    *m_maxZ   = nullptr;
    QCheckBox   *m_on     = nullptr;
};
