//
// Mesh25 — RawViewWindow.h
// Author : Sylvain Deguire (VA2OPS)
// Purpose: Raw packet viewer — every AX.25 frame the TNC hears or we send,
//          decoded header line + hex/ASCII dump. Network ▸ Raw packets…
//
#pragma once

#include <QWidget>
#include <QByteArray>

class QPlainTextEdit;
class QCheckBox;
class QLabel;

class RawViewWindow : public QWidget
{
    Q_OBJECT
public:
    explicit RawViewWindow(QWidget *parent = nullptr);

public slots:
    // tx: we sent it. decodedOk: it parsed as an AX.25 UI frame.
    void addFrame(bool tx, const QByteArray &ax25, bool decodedOk);

private:
    static QString hexDump(const QByteArray &b);

    QPlainTextEdit *m_text  = nullptr;
    QCheckBox      *m_pause = nullptr;
    QCheckBox      *m_hex   = nullptr;
    QLabel         *m_count = nullptr;
    int m_rx = 0, m_tx = 0;
};
