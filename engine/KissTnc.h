//
// Mesh25 — KissTnc.h
// Author : Sylvain Deguire (VA2OPS)
// Purpose: Qt transport to a KISS TNC — TCP ("kiss://host:port", e.g. Direwolf)
//          or a serial device (e.g. /dev/et-kiss for a D72/D750 USB/BT KISS).
//          Uses the tested pure-C++ Ax25 + KissFraming underneath; this layer is
//          just the Qt socket/serial plumbing + auto-reconnect.
//
#pragma once
#include <QObject>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include "KissFraming.h"

class QTcpSocket;
class QSerialPort;
class QTimer;

class KissTnc : public QObject {
    Q_OBJECT
public:
    explicit KissTnc(QObject *parent = nullptr);
    ~KissTnc() override;

    // device: "kiss://host:port" (TCP) or a serial path like "/dev/et-kiss".
    void open(const QString &device, int baud = 9600);
    void close();
    bool isConnected() const;
    QString status() const { return m_status; }

    // Transmit a Mesh25 frame: source/dest callsigns + the info payload (a
    // serialized Mesh25 Packet). Returns false if not connected.
    bool send(const QString &source, const QString &dest, const QByteArray &info,
              const QStringList &path = QStringList());

signals:
    void opened();
    void closed();
    void statusChanged(const QString &msg);
    void frameReceived(const QString &source, const QString &dest,
                       const QStringList &path, const QByteArray &info);

private slots:
    void onReadyRead();
    void onConnected();
    void onDisconnected();
    void onErrorOccurred();
    void retryConnect();

private:
    void setStatus(const QString &s);
    void writeBytes(const QByteArray &b);

    QString       m_device;
    int           m_baud = 9600;
    bool          m_serialMode = false;
    QString       m_host;
    quint16       m_port = 8001;

    QTcpSocket   *m_sock   = nullptr;
    QSerialPort  *m_serial = nullptr;
    QTimer       *m_retry  = nullptr;
    QString       m_status;

    mesh25::KissDecoder m_decoder;   // stateful RX reassembly (split-frame safe)
};
