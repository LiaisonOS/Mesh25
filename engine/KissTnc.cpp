//
// Mesh25 — KissTnc.cpp
//
#include "KissTnc.h"
#include "Ax25.h"
#include <QTcpSocket>
#include <QSerialPort>
#include <QTimer>
#include <vector>

static std::vector<uint8_t> toVec(const QByteArray &b)
{ return std::vector<uint8_t>(b.begin(), b.end()); }

static QByteArray toQB(const std::vector<uint8_t> &v)
{ return QByteArray(reinterpret_cast<const char *>(v.data()), (int)v.size()); }

KissTnc::KissTnc(QObject *parent) : QObject(parent)
{
    m_retry = new QTimer(this);
    m_retry->setInterval(5000);
    connect(m_retry, &QTimer::timeout, this, &KissTnc::retryConnect);
}

KissTnc::~KissTnc() { close(); }

void KissTnc::open(const QString &device, int baud)
{
    close();
    m_device = device.trimmed();
    m_baud   = baud;
    m_decoder.reset();

    if (m_device.startsWith("kiss://", Qt::CaseInsensitive)) {
        m_serialMode = false;
        const QString hp = m_device.mid(7);          // host:port
        const int colon = hp.lastIndexOf(':');
        m_host = colon > 0 ? hp.left(colon) : hp;
        m_port = colon > 0 ? hp.mid(colon + 1).toUShort() : 8001;
        if (m_host.isEmpty()) m_host = "127.0.0.1";
        m_sock = new QTcpSocket(this);
        connect(m_sock, &QTcpSocket::connected,     this, &KissTnc::onConnected);
        connect(m_sock, &QTcpSocket::disconnected,  this, &KissTnc::onDisconnected);
        connect(m_sock, &QTcpSocket::errorOccurred, this, &KissTnc::onErrorOccurred);
        connect(m_sock, &QTcpSocket::readyRead,     this, &KissTnc::onReadyRead);
    } else {
        m_serialMode = true;
        m_serial = new QSerialPort(this);
        m_serial->setPortName(m_device);
        m_serial->setBaudRate(m_baud);
        connect(m_serial, &QSerialPort::readyRead,      this, &KissTnc::onReadyRead);
        connect(m_serial, &QSerialPort::errorOccurred,  this, &KissTnc::onErrorOccurred);
    }
    m_retry->start();
    retryConnect();
}

void KissTnc::close()
{
    if (m_retry) m_retry->stop();
    if (m_sock)   { m_sock->disconnect(this);   m_sock->abort();  m_sock->deleteLater();   m_sock = nullptr; }
    if (m_serial) { m_serial->disconnect(this); if (m_serial->isOpen()) m_serial->close();
                    m_serial->deleteLater(); m_serial = nullptr; }
}

bool KissTnc::isConnected() const
{
    if (m_serialMode) return m_serial && m_serial->isOpen();
    return m_sock && m_sock->state() == QAbstractSocket::ConnectedState;
}

void KissTnc::retryConnect()
{
    if (isConnected()) return;
    if (m_serialMode) {
        if (m_serial && m_serial->open(QIODevice::ReadWrite)) {
            onConnected();
        } else {
            setStatus(QString("KISS serial %1 unavailable — will retry").arg(m_device));
        }
    } else if (m_sock) {
        if (m_sock->state() != QAbstractSocket::UnconnectedState) m_sock->abort();
        m_sock->connectToHost(m_host, m_port);
    }
}

void KissTnc::onConnected()
{
    setStatus(QString("KISS connected (%1)").arg(m_device));
    emit opened();
}

void KissTnc::onDisconnected()
{
    setStatus("KISS disconnected — will retry");
    emit closed();
}

void KissTnc::onErrorOccurred()
{
    setStatus("KISS error — will retry");
    emit closed();
}

void KissTnc::onReadyRead()
{
    QByteArray chunk = m_serialMode ? m_serial->readAll() : m_sock->readAll();
    std::vector<std::vector<uint8_t>> frames;
    m_decoder.feed(toVec(chunk), frames);
    for (const auto &f : frames) {
        mesh25::Ax25Frame af;
        if (!mesh25::ax25DecodeUi(f, af)) continue;
        QStringList path;
        for (const auto &p : af.path) path << QString::fromStdString(p);
        emit frameReceived(QString::fromStdString(af.source),
                           QString::fromStdString(af.dest), path, toQB(af.info));
    }
}

bool KissTnc::send(const QString &source, const QString &dest, const QByteArray &info,
                   const QStringList &path)
{
    if (!isConnected()) return false;
    std::vector<std::string> p;
    for (const QString &h : path) p.push_back(h.toStdString());
    auto ax25 = mesh25::ax25EncodeUi(source.toStdString(), dest.toStdString(), p, toVec(info));
    writeBytes(toQB(mesh25::kissWrap(ax25)));
    return true;
}

void KissTnc::writeBytes(const QByteArray &b)
{
    if (m_serialMode) { if (m_serial) m_serial->write(b); }
    else              { if (m_sock)   m_sock->write(b); }
}

void KissTnc::setStatus(const QString &s)
{
    m_status = s;
    emit statusChanged(s);
}
