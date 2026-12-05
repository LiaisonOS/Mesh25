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
    void reconnect();                     // drop everything and open the same device again
    bool isConnected() const;
    QString device() const { return m_device; }
    qint64 pendingBytes() const;          // written but not yet handed to the TNC
    QString status() const { return m_status; }

    // Transmit a Mesh25 frame: source/dest callsigns + the info payload (a
    // serialized Mesh25 Packet). Returns false if not connected.
    bool send(const QString &source, const QString &dest, const QByteArray &info,
              const QStringList &path = QStringList());

signals:
    void opened();
    void closed();
    void statusChanged(const QString &msg);
    // Serial TNC: is it really in KISS mode? (a TH-D72 at its cmd: prompt opens
    // fine but neither sends nor receives KISS frames)
    void kissState(bool ok, const QString &msg);
    void frameReceived(const QString &source, const QString &dest,
                       const QStringList &path, const QByteArray &info);
    // Every AX.25 frame on the wire, both directions, for the raw packet
    // viewer. tx: we sent it. decodedOk: it parsed as an AX.25 UI frame.
    void rawFrame(bool tx, const QByteArray &ax25, bool decodedOk);

private slots:
    void onReadyRead();
    void onConnected();
    void onDisconnected();
    void onErrorOccurred();
    void retryConnect();

private:
    void setStatus(const QString &s);
    void prepSerial();                    // never drop DTR (it throws a TH-D72 out of KISS)
    void startKissProbe();                // CR -> "cmd:" back means not in KISS
    void finishKissProbe();
    void sendKissOn();                    // KISS ON + RESTART, as the mode start does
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
    bool          m_up = false;          // we told the engine "opened" (and not "closed" since)
    QTimer       *m_probe = nullptr;
    bool          m_probing = false;
    QByteArray    m_probeBuf;
    bool          m_notKiss = false;     // the TNC answered with its command prompt
    QList<QByteArray> m_heldTx;           // frames sent during the 1.5 s check: go out after it
    quint64       m_devId = 0;           // the device we opened (st_rdev): a different one = re-plugged
    qint64        m_lastRx = 0;          // last KISS frame from the TNC (text does not count)
    QByteArray    m_text;                // TNC text outside KISS frames, across reads (it comes 1 byte at a time)
    qint64        m_lastProbe = 0;       // last KISS check
    bool          deviceStillOurs() const;
    QList<qint64> m_kissOnAt;            // KISS ON + RESTART sent (limit the retries)

    mesh25::KissDecoder m_decoder;   // stateful RX reassembly (split-frame safe)
};
