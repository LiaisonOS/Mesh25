//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : December 2026
// Purpose : SAR Object Library manager — every organization defines the
//           evidence catalog that suits its needs. Edits categories/types,
//           saves objects-catalog.json (minting the library uuid ONCE), and
//           exports the two files a team distributes by email: the catalog
//           .json for the other Mesh25 stations, and the ATAK iconset .zip
//           (generated glyph icons) the devices import into their palette.
//
#pragma once

#include <QDialog>
#include <QImage>
#include "SarCatalog.h"

class QLineEdit;
class QLabel;
class QListWidget;

class ObjectManagerDialog : public QDialog
{
    Q_OBJECT
public:
    explicit ObjectManagerDialog(QWidget *parent = nullptr);

    // The desktop station's active catalog file (same data dir as objects.txt).
    static QString catalogPath();
    // One generated type icon: rounded tile in the category color, short label.
    static QImage glyph(const QString &label, const QColor &bg, int sz = 48);

private:
    void rebuildCategories(int selectRow = 0);
    void rebuildTypes(int selectRow = 0);
    void updatePreview();
    int  curCat() const;
    bool saveNow();                                 // writes the file, mints uuid once
    void exportCatalog();
    void importCatalog();
    void exportIconset();
    void resetToDefault();

    mesh25::SarCatalogData m_cat;
    QLineEdit   *m_org      = nullptr;
    QLabel      *m_uuid     = nullptr;
    QListWidget *m_catList  = nullptr;
    QListWidget *m_typeList = nullptr;
    QLabel      *m_preview  = nullptr;
    bool         m_dirty    = false;
};
