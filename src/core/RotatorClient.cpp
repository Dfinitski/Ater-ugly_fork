#include "RotatorClient.h"

#include <QDateTime>
#include <QHostInfo>
#include <QLoggingCategory>
#include <QNetworkDatagram>
#include <QRegularExpression>
#include <QTcpSocket>
#include <QTimer>
#include <QUdpSocket>

#include <cmath>

Q_LOGGING_CATEGORY(lcRotator, "aether.rotator")

namespace AetherSDR {

namespace {

constexpr int kPollMs = 1000;
constexpr int kRetryMs = 3000;
constexpr int kSilentMs = 3500;       // no heading for this long: offline

QByteArray num(double v)
{
    return QByteArray::number(v, 'f', 1);   // always a point
}

double wrap360(double az)
{
    double a = std::fmod(az, 360.0);
    if (a < 0.0)
        a += 360.0;
    return a;
}

} // namespace

RotatorClient::RotatorClient(QObject* parent) : QObject(parent)
{
    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(kPollMs);
    connect(m_pollTimer, &QTimer::timeout, this, &RotatorClient::poll);
    m_retryTimer = new QTimer(this);
    m_retryTimer->setSingleShot(true);
    m_retryTimer->setInterval(kRetryMs);
    connect(m_retryTimer, &QTimer::timeout, this, &RotatorClient::connectTcp);
}

RotatorClient::~RotatorClient()
{
    stopLink();
}

void RotatorClient::start(Link link, const QString& host, quint16 port)
{
    stopLink();
    m_link = link;
    m_host = host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : host.trimmed();
    m_port = port;
    m_running = true;
    m_lastError.clear();
    qCInfo(lcRotator).noquote() << "Rotator:" << (link == Link::PstRotator ? "PSTRotator UDP" : "rotctld TCP")
                                << m_host << m_port;
    if (m_link == Link::PstRotator) {
        // The address once (a name is looked up blocking -- short, and only here).
        m_addr = QHostAddress(m_host);
        if (m_addr.isNull()) {
            const QHostInfo hi = QHostInfo::fromName(m_host);
            for (const QHostAddress& a : hi.addresses()) {
                if (a.protocol() == QAbstractSocket::IPv4Protocol) {
                    m_addr = a;
                    break;
                }
            }
        }
        if (m_addr.isNull()) {
            setError(QStringLiteral("Unknown host %1").arg(m_host));
        }
        m_udp = new QUdpSocket(this);
        // PSTRotator answers to port + 1.
        if (!m_udp->bind(QHostAddress::AnyIPv4, static_cast<quint16>(m_port + 1),
                         QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
            setError(QStringLiteral("Cannot listen on UDP %1: %2")
                         .arg(m_port + 1).arg(m_udp->errorString()));
        }
        connect(m_udp, &QUdpSocket::readyRead, this, &RotatorClient::onUdpReady);
    } else {
        m_tcp = new QTcpSocket(this);
        connect(m_tcp, &QTcpSocket::connected, this, &RotatorClient::onTcpConnected);
        connect(m_tcp, &QTcpSocket::disconnected, this, &RotatorClient::onTcpDisconnected);
        connect(m_tcp, &QTcpSocket::readyRead, this, &RotatorClient::onTcpReady);
        connect(m_tcp, &QAbstractSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
            if (!m_tcp)
                return;
            setError(m_tcp->errorString());
            if (m_tcp->state() != QAbstractSocket::ConnectedState && m_running)
                m_retryTimer->start();
        });
        connectTcp();
    }
    m_pollTimer->start();
    poll();
    emit stateChanged();
}

void RotatorClient::stopLink()
{
    const bool was = m_running;
    m_running = false;
    m_pollTimer->stop();
    m_retryTimer->stop();
    if (m_udp) {
        m_udp->close();
        m_udp->deleteLater();
        m_udp = nullptr;
    }
    if (m_tcp) {
        m_tcp->disconnect(this);
        m_tcp->abort();
        m_tcp->deleteLater();
        m_tcp = nullptr;
    }
    m_tcpBuf.clear();
    m_awaitPos = 0;
    m_online = false;
    m_hasHeading = false;
    if (was) {
        qCInfo(lcRotator) << "Rotator: link closed";
        emit stateChanged();
    }
}

void RotatorClient::connectTcp()
{
    if (!m_running || !m_tcp)
        return;
    if (m_tcp->state() != QAbstractSocket::UnconnectedState)
        m_tcp->abort();
    m_tcpBuf.clear();
    m_awaitPos = 0;
    m_tcp->connectToHost(m_host, m_port);
}

void RotatorClient::onTcpConnected()
{
    qCInfo(lcRotator) << "Rotator: rotctld connected";
    m_lastError.clear();
    m_awaitPos = 0;
    poll();
    emit stateChanged();
}

void RotatorClient::onTcpDisconnected()
{
    qCInfo(lcRotator) << "Rotator: rotctld disconnected";
    setOnline(false);
    if (m_running)
        m_retryTimer->start();
}

void RotatorClient::poll()
{
    if (!m_running)
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_online && now - m_lastHeardMs > kSilentMs)
        setOnline(false);
    if (m_link == Link::PstRotator) {
        sendPst(QByteArrayLiteral("AZ?"));
    } else if (m_tcp && m_tcp->state() == QAbstractSocket::ConnectedState) {
        // One 'p' at a time; a lost answer is given up after a few seconds.
        if (m_awaitPos > 0 && now - m_pSentMs < kSilentMs)
            return;
        m_awaitPos = 2;
        m_pSentMs = now;
        sendRotctld(QByteArrayLiteral("p"));
    }
}

void RotatorClient::sendPst(const QByteArray& body)
{
    if (!m_udp || m_addr.isNull())
        return;
    const QByteArray msg = QByteArrayLiteral("<PST>") + body + QByteArrayLiteral("</PST>");
    if (m_udp->writeDatagram(msg, m_addr, m_port) < 0)
        setError(m_udp->errorString());
}

void RotatorClient::sendRotctld(const QByteArray& line)
{
    if (!m_tcp || m_tcp->state() != QAbstractSocket::ConnectedState)
        return;
    m_tcp->write(line + '\n');
}

void RotatorClient::onUdpReady()
{
    // "AZ:123.4" (CR), possibly with "EL:..." in the same datagram.
    static const QRegularExpression reAz(QStringLiteral("AZ:\\s*(-?\\d+(?:\\.\\d+)?)"));
    while (m_udp && m_udp->hasPendingDatagrams()) {
        const QNetworkDatagram d = m_udp->receiveDatagram();
        const QString text = QString::fromLatin1(d.data());
        const QRegularExpressionMatch m = reAz.match(text);
        if (m.hasMatch()) {
            bool ok = false;
            const double az = m.captured(1).toDouble(&ok);
            if (ok)
                gotHeading(az);
        }
    }
}

void RotatorClient::onTcpReady()
{
    if (!m_tcp)
        return;
    m_tcpBuf += m_tcp->readAll();
    int nl;
    while ((nl = m_tcpBuf.indexOf('\n')) >= 0) {
        const QByteArray line = m_tcpBuf.left(nl).trimmed();
        m_tcpBuf.remove(0, nl + 1);
        if (line.isEmpty())
            continue;
        if (line.startsWith("RPRT")) {
            const int code = line.mid(4).trimmed().toInt();
            if (code < 0) {
                setError(QStringLiteral("rotctld error %1").arg(code));
                m_awaitPos = 0;   // a failed 'p' answers RPRT alone
            }
            continue;
        }
        bool ok = false;
        // Extended answers carry "Azimuth: 123.0"; plain ones the number.
        QByteArray v = line;
        const int colon = v.indexOf(':');
        if (colon >= 0)
            v = v.mid(colon + 1).trimmed();
        const double x = v.toDouble(&ok);
        if (!ok)
            continue;
        if (m_awaitPos == 2) {
            m_awaitPos = 1;
            gotHeading(x);
        } else if (m_awaitPos == 1) {
            m_awaitPos = 0;
            m_elevation = x;
        }
    }
}

void RotatorClient::gotHeading(double az)
{
    m_lastHeardMs = QDateTime::currentMSecsSinceEpoch();
    if (!m_lastError.isEmpty()) {
        m_lastError.clear();
        emit stateChanged();
    }
    setOnline(true);
    const bool changed = !m_hasHeading || std::abs(az - m_heading) > 0.05;
    m_hasHeading = true;
    m_heading = az;
    if (changed)
        emit headingChanged(az);
}

void RotatorClient::setOnline(bool online)
{
    if (online == m_online)
        return;
    m_online = online;
    qCInfo(lcRotator) << "Rotator:" << (online ? "heading coming in" : "no heading");
    emit stateChanged();
}

void RotatorClient::setError(const QString& text)
{
    if (text == m_lastError)
        return;
    m_lastError = text;
    qCInfo(lcRotator).noquote() << "Rotator:" << text;
    emit stateChanged();
}

bool RotatorClient::turnTo(double azimuth)
{
    if (!m_running || !std::isfinite(azimuth))
        return false;
    const double az = wrap360(azimuth);
    qCInfo(lcRotator).noquote() << "Rotator: turn to" << QString::fromLatin1(num(az));
    if (m_link == Link::PstRotator) {
        sendPst(QByteArrayLiteral("<AZIMUTH>") + num(az) + QByteArrayLiteral("</AZIMUTH>"));
    } else {
        if (!m_tcp || m_tcp->state() != QAbstractSocket::ConnectedState)
            return false;
        sendRotctld(QByteArrayLiteral("P ") + num(az) + ' ' + num(m_elevation));
    }
    return true;
}

bool RotatorClient::stopRotator()
{
    if (!m_running)
        return false;
    qCInfo(lcRotator) << "Rotator: stop";
    if (m_link == Link::PstRotator)
        sendPst(QByteArrayLiteral("<STOP>1</STOP>"));
    else
        sendRotctld(QByteArrayLiteral("S"));
    return true;
}

bool RotatorClient::park()
{
    if (!m_running)
        return false;
    qCInfo(lcRotator) << "Rotator: park";
    if (m_link == Link::PstRotator)
        sendPst(QByteArrayLiteral("<PARK>1</PARK>"));
    else
        sendRotctld(QByteArrayLiteral("K"));
    return true;
}

} // namespace AetherSDR
