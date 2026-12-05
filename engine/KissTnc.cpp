//
// Mesh25 — KissTnc.cpp
//
#include "KissTnc.h"
#include "Ax25.h"
#include <QTcpSocket>
#include <QSerialPort>
#include <QTimer>
#include <QFile>
#include <QDir>
#include <QDateTime>
#include <vector>
#include <algorithm>
#include <termios.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <cerrno>

static std::vector<uint8_t> toVec(const QByteArray &b)
{ return std::vector<uint8_t>(b.begin(), b.end()); }

static QByteArray toQB(const std::vector<uint8_t> &v)
{ return QByteArray(reinterpret_cast<const char *>(v.data()), (int)v.size()); }

// The KISS link trail (field diagnosis): every status line, and the raw
// reply to each KISS check, to ~/.local/share/liaisonos/mesh25/kiss.log.
static void kissLog(const QString &line)
{
    const QString dir = QDir::homePath() + "/.local/share/liaisonos/mesh25";
    QDir().mkpath(dir);
    QFile f(dir + "/kiss.log");
    if (f.size() > 512 * 1024) f.remove();                // keep it small
    if (!f.open(QIODevice::Append | QIODevice::Text)) return;
    f.write((QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss.zzz") + "  " + line + "\n").toUtf8());
}

static QString shown(const QByteArray &b)
{
    QString out;
    for (unsigned char c : b.left(80)) {
        if (c == 0xC0)            out += "<C0>";
        else if (c == '\r')       out += "\\r";
        else if (c == '\n')       out += "\\n";
        else if (c >= 32 && c < 127) out += QChar(c);
        else                      out += QString("<%1>").arg(c, 2, 16, QChar('0'));
    }
    return out;
}

KissTnc::KissTnc(QObject *parent) : QObject(parent)
{
    m_retry = new QTimer(this);
    m_retry->setInterval(5000);
    connect(m_retry, &QTimer::timeout, this, &KissTnc::retryConnect);
    m_probe = new QTimer(this);
    m_probe->setSingleShot(true);
    connect(m_probe, &QTimer::timeout, this, &KissTnc::finishKissProbe);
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

void KissTnc::reconnect()
{
    if (m_device.isEmpty()) return;
    // A serial TNC that is still there: do NOT close it (closing can drop DTR
    // and throw a TH-D72 out of KISS) - check it is in KISS, fix it if not.
    if (m_serialMode && m_serial && m_serial->isOpen() && QFile::exists(m_device)) {
        setStatus(QString("Checking the KISS TNC (%1)…").arg(m_device));
        m_kissOnAt.clear();                          // a manual try gets fresh attempts
        startKissProbe();
        return;
    }
    const QString dev = m_device;
    setStatus(QString("KISS reconnecting (%1)…").arg(dev));
    if (m_up) { m_up = false; emit closed(); }
    open(dev, m_baud);
}

void KissTnc::close()
{
    if (m_retry) m_retry->stop();
    if (m_probe) m_probe->stop();
    m_probing = false;
    m_notKiss = false;
    m_heldTx.clear();
    m_up = false;
    if (m_sock)   { m_sock->disconnect(this);   m_sock->abort();  m_sock->deleteLater();   m_sock = nullptr; }
    if (m_serial) { m_serial->disconnect(this); if (m_serial->isOpen()) m_serial->close();
                    m_serial->deleteLater(); m_serial = nullptr; }
}

qint64 KissTnc::pendingBytes() const
{
    if (m_serialMode) return m_serial ? m_serial->bytesToWrite() : 0;
    return m_sock ? m_sock->bytesToWrite() : 0;
}

bool KissTnc::isConnected() const
{
    if (m_serialMode) return m_serial && m_serial->isOpen();
    return m_sock && m_sock->state() == QAbstractSocket::ConnectedState;
}

bool KissTnc::deviceStillOurs() const
{
    struct stat st;
    if (::stat(m_device.toLocal8Bit().constData(), &st) != 0) return false;   // gone (radio off, unplugged)
    return !m_devId || (quint64)st.st_rdev == m_devId;                       // same device, not a new one
}

void KissTnc::retryConnect()
{
    if (m_serialMode && isConnected()) {
        // Every 5 s: the radio can go off and come back WITHOUT the port ever
        // reporting an error (the USB chip may stay powered, or come back as
        // another tty). Then nothing would flow and nothing would say so.
        // A Bluetooth serial port (rfcomm) whose link dropped is "hung up":
        // it stays open and never dials the radio again until it is closed
        // and reopened. The modem-line query then fails with EIO.
        int lines = 0;
        const bool hungUp = ::ioctl((int)m_serial->handle(), TIOCMGET, &lines) < 0 && errno == EIO;
        if (hungUp || !deviceStillOurs()) {
            setStatus(hungUp ? QString("KISS serial %1: link dropped (Bluetooth?) — reopening").arg(m_device)
                             : QString("KISS serial %1 went away (radio off or re-plugged) — reopening").arg(m_device));
            m_serial->close();
            m_serial->clearError();
            if (m_probe) m_probe->stop();
            m_probing = false;
            m_heldTx.clear();
            m_devId = 0;
            if (m_up) { m_up = false; emit closed(); }
            return;                                     // the next tick opens the new one
        }
        // Silent for 30 s: is the TNC still in KISS? (a CR to the TNC
        // only - nothing goes on the air). A radio that rebooted to cmd: is
        // caught here and switched back.
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (!m_probing && now - std::max(m_lastRx, m_lastProbe) > 30000) startKissProbe();
        return;
    }
    if (isConnected()) return;
    if (m_serialMode) {
        if (m_serial && m_serial->open(QIODevice::ReadWrite)) {
            struct stat st;
            m_devId = (::stat(m_device.toLocal8Bit().constData(), &st) == 0) ? (quint64)st.st_rdev : 0;
            prepSerial();
            onConnected();
            startKissProbe();                // opened is not enough: is it in KISS?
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
    m_up = true;
    emit opened();
}

void KissTnc::onDisconnected()
{
    setStatus("KISS disconnected — will retry");
    if (m_up) { m_up = false; emit closed(); }
}

void KissTnc::onErrorOccurred()
{
    if (m_serialMode) {
        if (!m_serial) return;
        const auto err = m_serial->error();
        if (err == QSerialPort::NoError) return;              // Qt also reports "no error"
        if (!m_serial->isOpen()) {                            // a failed open: the retry handles it
            setStatus(QString("KISS serial %1: %2 — will retry").arg(m_device, m_serial->errorString()));
            return;
        }
        const bool bt = m_device.contains("rfcomm");
        if (err != QSerialPort::ResourceError && !(bt && (err == QSerialPort::ReadError || err == QSerialPort::WriteError))) {
            // Not a lost device: keep the port exactly as it is (closing it
            // can throw a TH-D72 out of KISS). 2.4.9 behaviour.
            setStatus(QString("KISS serial %1: %2 (port kept open)").arg(m_device, m_serial->errorString()));
            m_serial->clearError();
            return;
        }
        // The device went away (radio off, USB unplugged): the port stays
        // "open" on a dead device - close it so the retry opens the new one.
        setStatus(QString("KISS serial %1 lost (%2) — will retry").arg(m_device, m_serial->errorString()));
        m_serial->close();
        m_serial->clearError();
        if (m_probe) m_probe->stop();
        m_probing = false;
    } else {
        if (!m_sock) return;
        setStatus(QString("KISS %1: %2 — will retry").arg(m_device, m_sock->errorString()));
        if (m_sock->state() != QAbstractSocket::UnconnectedState) m_sock->abort();
    }
    if (m_up) { m_up = false; emit closed(); }
}

void KissTnc::prepSerial()
{
    // Closing a tty with HUPCL lowers DTR, which bounces a TH-D72 out of KISS
    // to its cmd: prompt (same as the mode start's "stty -hupcl"). Clear it on
    // our side too and keep DTR up. The port is only ever closed when the
    // device is gone (or Mesh25 quits).
    m_serial->setFlowControl(QSerialPort::NoFlowControl);
    const int fd = (int)m_serial->handle();
    struct termios t;
    if (fd >= 0 && tcgetattr(fd, &t) == 0) {
        t.c_cflag &= ~HUPCL;
        t.c_cflag |= CLOCAL;
        tcsetattr(fd, TCSANOW, &t);
    }
    m_serial->setDataTerminalReady(true);
}

void KissTnc::startKissProbe()
{
    if (!m_serialMode || !m_serial || !m_serial->isOpen()) return;
    onReadyRead();                               // frames already waiting: processed, not lost
    m_probing = false;
    m_lastProbe = QDateTime::currentMSecsSinceEpoch();
    m_probeBuf.clear();
    m_probing = true;
    m_serial->write("\r");                      // KISS swallows it; cmd: answers it
    m_probe->start(1500);
}

void KissTnc::finishKissProbe()
{
    if (!m_probing) return;
    m_probing = false;
    kissLog(QString("KISS check on %1: %2 byte(s) back: %3")
                .arg(m_device).arg(m_probeBuf.size()).arg(m_probeBuf.isEmpty() ? QString("(silence)") : shown(m_probeBuf)));
    if (m_probeBuf.contains('\xC0') || !m_probeBuf.toLower().contains("cmd")) {
        // KISS framing seen, or silence (an idle KISS TNC says nothing).
        const bool was = m_notKiss;
        m_notKiss = false;
        if (was) setStatus(QString("KISS TNC back in KISS mode (%1)").arg(m_device));
        for (const QByteArray &f : m_heldTx) writeBytes(f);
        m_heldTx.clear();
        emit kissState(true, QString());
        return;
    }
    // It answered with its command prompt: not in KISS. Nothing would be sent
    // or received - say so, and switch it to KISS as the mode start does.
    m_notKiss = true;
    if (!m_heldTx.isEmpty()) {
        setStatus(QString("%1 frame(s) not sent: the TNC is not in KISS mode").arg(m_heldTx.size()));
        m_heldTx.clear();
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    while (!m_kissOnAt.isEmpty() && now - m_kissOnAt.first() > 120000) m_kissOnAt.removeFirst();
    if (m_kissOnAt.size() >= 2) {
        const QString msg = "The TNC stays at its command prompt (cmd:) - switch it to KISS on the "
                            "radio, or stop and start the mode again.";
        setStatus(msg);
        emit kissState(false, msg);
        return;
    }
    const QString msg = "The TNC answered with its command prompt (cmd:) - it is NOT in KISS mode. "
                        "Switching it to KISS (KISS ON + RESTART)…";
    setStatus(msg);
    emit kissState(false, msg);
    sendKissOn();
}

void KissTnc::sendKissOn()
{
    if (!m_serial || !m_serial->isOpen()) return;
    m_kissOnAt.append(QDateTime::currentMSecsSinceEpoch());
    m_serial->write("\r\r");                     // a clean prompt
    QTimer::singleShot(400, this, [this] {
        if (m_serial && m_serial->isOpen()) m_serial->write("KISS ON\r");
    });
    QTimer::singleShot(900, this, [this] {
        if (m_serial && m_serial->isOpen()) m_serial->write("RESTART\r");
    });
    // RESTART reboots the TNC: its USB port usually goes away and comes back
    // (the retry reopens it and checks again). If it did not, check again here.
    QTimer::singleShot(8000, this, [this] {
        if (m_serial && m_serial->isOpen() && QFile::exists(m_device)) startKissProbe();
    });
}

void KissTnc::onReadyRead()
{
    QByteArray chunk = m_serialMode ? m_serial->readAll() : m_sock->readAll();
    // Only a KISS frame proves the TNC is in KISS: its text (a TH-D72 prints
    // one byte per read) must not hold off the silence check.
    if (chunk.contains('\xC0')) { m_lastRx = QDateTime::currentMSecsSinceEpoch(); m_text.clear(); }
    if (m_probing) m_probeBuf += chunk;
    else if (m_serialMode && !chunk.isEmpty() && !chunk.contains('\xC0')) {
        m_text += chunk;
        const bool prompt = m_text.toLower().contains("cmd:");
        if (prompt || m_text.contains('\n') || m_text.size() >= 80) {
            kissLog(QString("TNC text outside KISS frames: %1").arg(shown(m_text)));
            m_text.clear();
        }
        // A TNC back at its command prompt (power cycle, or our frame typed
        // into it) prints "cmd:": check right away instead of waiting.
        if (prompt && !m_notKiss)
            QTimer::singleShot(0, this, [this] { if (!m_probing) startKissProbe(); });
    }
    std::vector<std::vector<uint8_t>> frames;
    m_decoder.feed(toVec(chunk), frames);
    for (const auto &f : frames) {
        mesh25::Ax25Frame af;
        const bool decodedOk = mesh25::ax25DecodeUi(f, af);
        emit rawFrame(false, toQB(f), decodedOk);
        if (!decodedOk) continue;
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
    if (m_notKiss) return false;                 // a frame typed into a cmd: prompt is garbage
    std::vector<std::string> p;
    for (const QString &h : path) p.push_back(h.toStdString());
    auto ax25 = mesh25::ax25EncodeUi(source.toStdString(), dest.toStdString(), p, toVec(info));
    emit rawFrame(true, toQB(ax25), true);
    const QByteArray wire = toQB(mesh25::kissWrap(ax25));
    if (m_probing) { m_heldTx.append(wire); return true; }   // goes out once the check passes
    writeBytes(wire);
    return true;
}

void KissTnc::writeBytes(const QByteArray &b)
{
    if (m_serialMode) { if (m_serial) m_serial->write(b); }
    else              { if (m_sock)   m_sock->write(b); }
}

void KissTnc::setStatus(const QString &s)
{
    kissLog(s);
    m_status = s;
    emit statusChanged(s);
}
