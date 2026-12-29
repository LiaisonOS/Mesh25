//
// Mesh25 — RawViewWindow.cpp
// Author : Sylvain Deguire (VA2OPS)
// Purpose: Raw packet viewer — every AX.25 frame the TNC hears or we send,
//          decoded header line + hex/ASCII dump. Network ▸ Raw packets…
//
#include "Instance.h"
#include "RawViewWindow.h"
#include "Theme.h"
#include "Ax25.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPlainTextEdit>
#include <QCheckBox>
#include <QPushButton>
#include <QLabel>
#include <QDateTime>
#include <QFontDatabase>
#include <QScrollBar>

RawViewWindow::RawViewWindow(QWidget *parent) : QWidget(parent)
{
    setWindowTitle(QStringLiteral("Mesh25 — Raw packets") + (mesh25::instanceName().isEmpty() ? QString() : QStringLiteral("  [") + mesh25::instanceLabel() + QStringLiteral("]")));
    resize(760, 480);

    auto *lay = new QVBoxLayout(this);

    auto *bar = new QHBoxLayout;
    m_pause = new QCheckBox("Pause");
    m_hex   = new QCheckBox("Hex dump");
    m_hex->setChecked(true);
    auto *clear = new QPushButton("Clear");
    m_count = new QLabel("0 RX — 0 TX");
    bar->addWidget(m_pause);
    bar->addWidget(m_hex);
    bar->addWidget(clear);
    bar->addStretch(1);
    bar->addWidget(m_count);
    lay->addLayout(bar);

    m_text = new QPlainTextEdit;
    m_text->setReadOnly(true);
    m_text->setMaximumBlockCount(5000);
    m_text->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    lay->addWidget(m_text, 1);

    connect(clear, &QPushButton::clicked, this, [this]() {
        m_text->clear();
        m_rx = m_tx = 0;
        m_count->setText("0 RX — 0 TX");
    });
}

void RawViewWindow::addFrame(bool tx, const QByteArray &ax25, bool decodedOk)
{
    if (m_pause->isChecked()) return;
    (tx ? m_tx : m_rx) += 1;
    m_count->setText(QString("%1 RX — %2 TX").arg(m_rx).arg(m_tx));

    QString head;
    if (decodedOk) {
        mesh25::Ax25Frame af;
        const std::vector<uint8_t> v(ax25.begin(), ax25.end());
        if (mesh25::ax25DecodeUi(v, af)) {
            head = QString("%1 > %2").arg(QString::fromStdString(af.source),
                                          QString::fromStdString(af.dest));
            QStringList path;
            for (const auto &p : af.path) path << QString::fromStdString(p);
            if (!path.isEmpty()) head += " via " + path.join(',');
            head += QString("  info %1 B").arg(int(af.info.size()));
        }
    }
    if (head.isEmpty()) head = "not an AX.25 UI frame";

    auto *sb = m_text->verticalScrollBar();
    const bool atBottom = sb->value() >= sb->maximum() - 4;

    const QString ts  = QDateTime::currentDateTime().toString("HH:mm:ss.zzz");
    const QString col = tx ? Mesh25Theme::accent() : decodedOk ? "" : "#ff6b6b";
    QString line = QString("%1 %2 %3 B  %4").arg(ts, tx ? "TX" : "RX")
                       .arg(ax25.size(), 3).arg(head);
    if (col.isEmpty())
        m_text->appendPlainText(line);
    else
        m_text->appendHtml(QString("<span style=\"color:%1\"><b>%2</b></span>")
                               .arg(col, line.toHtmlEscaped()));
    if (m_hex->isChecked()) m_text->appendPlainText(hexDump(ax25));

    if (atBottom) sb->setValue(sb->maximum());
}

QString RawViewWindow::hexDump(const QByteArray &b)
{
    QString out;
    for (int off = 0; off < b.size(); off += 16) {
        QString hex, asc;
        for (int i = 0; i < 16; ++i) {
            if (off + i < b.size()) {
                const uchar c = uchar(b.at(off + i));
                hex += QString("%1 ").arg(c, 2, 16, QChar('0'));
                asc += (c >= 0x20 && c < 0x7f) ? QChar(c) : QChar('.');
            } else {
                hex += "   ";
            }
            if (i == 7) hex += ' ';
        }
        if (!out.isEmpty()) out += '\n';
        out += QString("  %1  %2 %3").arg(off, 4, 16, QChar('0')).arg(hex, asc);
    }
    return out;
}
