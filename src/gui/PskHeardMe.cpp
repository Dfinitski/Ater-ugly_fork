// Who hears me (PSK Reporter's MQTT feed): see PskHeardMe.h.
#include "gui/PskHeardMe.h"

#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QSslSocket>
#include <QTimeZone>
#include <QTimer>
#include <QDebug>

#include <algorithm>

namespace AetherSDR {

namespace {
const char* kHost = "mqtt.pskreporter.info";
constexpr quint16 kPort = 1884;            // MQTT over TLS
constexpr int kKeepAliveSec = 60;
constexpr int kKeepSec = 3 * 3600;         // the reports kept
} // namespace

PskHeardMe::PskHeardMe(QObject* parent) : QObject(parent)
{
    m_ping = new QTimer(this);
    m_ping->setInterval((kKeepAliveSec - 10) * 1000);
    connect(m_ping, &QTimer::timeout, this, [this] {
        if (m_connected)
            sendPacket(0xC0, QByteArray());   // PINGREQ
    });
    m_retry = new QTimer(this);
    m_retry->setSingleShot(true);
    connect(m_retry, &QTimer::timeout, this, [this] { apply(); });
}

PskHeardMe::~PskHeardMe()
{
    closeConnection();
}

void PskHeardMe::setCall(const QString& call)
{
    const QString c = call.trimmed().toUpper();
    if (c == m_call)
        return;
    m_call = c;
    m_reports.clear();
    emit reportsChanged();
    apply();
}

void PskHeardMe::setEnabled(bool on)
{
    if (on == m_enabled)
        return;
    m_enabled = on;
    if (!on)
        m_reports.clear();
    emit reportsChanged();
    apply();
}

void PskHeardMe::apply()
{
    if (!m_enabled || m_call.isEmpty()) {
        m_retry->stop();
        closeConnection();
        setState(m_enabled ? QStringLiteral("no call of mine") : QString());
        return;
    }
    if (m_sock && m_subscribedCall == m_call)
        return;                         // running (or connecting) for this call
    closeConnection();
    openConnection();
}

void PskHeardMe::openConnection()
{
    m_sock = new QSslSocket(this);
    m_in.clear();
    m_connected = false;
    m_subscribedCall = m_call;
    QSslSocket* s = m_sock;
    connect(s, &QSslSocket::encrypted, this, [this, s] {
        if (s != m_sock)
            return;
        // CONNECT: MQTT 3.1.1, a clean session, keep-alive 60 s, a client id
        // of our own (no '+' / '#'; the same id would knock another off).
        const QByteArray id = QStringLiteral("AetherSDR-%1")
            .arg(QRandomGenerator::global()->generate(), 8, 16, QLatin1Char('0')).toLatin1();
        QByteArray body = mqttString("MQTT");
        body.append(char(4));           // protocol level 3.1.1
        body.append(char(0x02));        // clean session
        body.append(char(kKeepAliveSec >> 8));
        body.append(char(kKeepAliveSec & 0xFF));
        body.append(mqttString(id));
        sendPacket(0x10, body);
        setState(QStringLiteral("connecting"));
    });
    connect(s, &QSslSocket::readyRead, this, [this, s] {
        if (s == m_sock)
            onReadyRead();
    });
    connect(s, &QSslSocket::disconnected, this, [this, s] {
        if (s != m_sock)
            return;
        qInfo() << "PSK heard-me: disconnected";
        scheduleReconnect();
    });
    connect(s, &QSslSocket::errorOccurred, this, [this, s](QAbstractSocket::SocketError) {
        if (s != m_sock)
            return;
        qWarning().noquote() << "PSK heard-me:" << s->errorString();
        scheduleReconnect();
    });
    setState(QStringLiteral("connecting"));
    s->connectToHostEncrypted(QString::fromLatin1(kHost), kPort);
}

void PskHeardMe::closeConnection()
{
    m_ping->stop();
    m_connected = false;
    m_subscribedCall.clear();
    if (!m_sock)
        return;
    QSslSocket* s = m_sock;
    m_sock = nullptr;                   // its signals are ignored from now on
    if (s->state() == QAbstractSocket::ConnectedState)
        s->write(QByteArray::fromHex("e000"));   // DISCONNECT
    s->disconnectFromHost();
    s->deleteLater();
}

void PskHeardMe::scheduleReconnect()
{
    closeConnection();
    if (!m_enabled || m_call.isEmpty())
        return;
    setState(QStringLiteral("no connection, again in %1 s").arg(m_retryMs / 1000));
    m_retry->start(m_retryMs);
    m_retryMs = std::min(m_retryMs * 2, 120000);
}

QByteArray PskHeardMe::mqttString(const QByteArray& s)
{
    QByteArray b;
    b.append(char((s.size() >> 8) & 0xFF));
    b.append(char(s.size() & 0xFF));
    b.append(s);
    return b;
}

void PskHeardMe::sendPacket(quint8 header, const QByteArray& body)
{
    if (!m_sock)
        return;
    QByteArray p;
    p.append(char(header));
    int len = body.size();
    do {                                // the remaining length, 7 bits a byte
        quint8 b = quint8(len % 128);
        len /= 128;
        if (len > 0)
            b |= 0x80;
        p.append(char(b));
    } while (len > 0);
    p.append(body);
    m_sock->write(p);
}

void PskHeardMe::onReadyRead()
{
    m_in.append(m_sock->readAll());
    for (;;) {
        if (m_in.size() < 2)
            return;
        int len = 0, mult = 1, i = 1;
        bool complete = false;
        while (i < m_in.size() && i <= 4) {
            const quint8 b = quint8(m_in.at(i));
            len += (b & 0x7F) * mult;
            mult *= 128;
            ++i;
            if (!(b & 0x80)) {
                complete = true;
                break;
            }
        }
        if (!complete) {
            if (i > 4) {                // not MQTT: start again
                scheduleReconnect();
                return;
            }
            return;
        }
        if (m_in.size() < i + len)
            return;
        const quint8 type = quint8(m_in.at(0)) >> 4;
        const QByteArray body = m_in.mid(i, len);
        m_in.remove(0, i + len);
        handlePacket(type, body);
        if (!m_sock)
            return;                     // closed meanwhile
    }
}

void PskHeardMe::handlePacket(quint8 type, const QByteArray& body)
{
    switch (type) {
    case 2: {                           // CONNACK
        if (body.size() < 2 || body.at(1) != 0) {
            qWarning() << "PSK heard-me: connection refused, code" << (body.size() >= 2 ? int(body.at(1)) : -1);
            scheduleReconnect();
            return;
        }
        m_connected = true;
        m_retryMs = 5000;
        m_ping->start();
        // SUBSCRIBE, packet id 1: everyone hearing my call (a '/' is '.').
        QString call = m_subscribedCall;
        call.replace(QLatin1Char('/'), QLatin1Char('.'));
        const QByteArray topic = QStringLiteral("pskr/filter/v2/+/+/%1/#").arg(call).toLatin1();
        QByteArray b;
        b.append(char(0));
        b.append(char(1));
        b.append(mqttString(topic));
        b.append(char(0));              // QoS 0
        sendPacket(0x82, b);
        qInfo().noquote() << "PSK heard-me: connected, subscribing" << topic;
        setState(QStringLiteral("listening"));
        break;
    }
    case 9:                             // SUBACK
        if (body.size() >= 3 && quint8(body.at(2)) == 0x80) {
            qWarning() << "PSK heard-me: subscription refused";
            setState(QStringLiteral("subscription refused"));
        }
        break;
    case 3: {                           // PUBLISH (QoS 0: no packet id)
        if (body.size() < 2)
            return;
        const int tlen = (quint8(body.at(0)) << 8) | quint8(body.at(1));
        if (body.size() < 2 + tlen)
            return;
        const QJsonObject o = QJsonDocument::fromJson(body.mid(2 + tlen)).object();
        if (o.isEmpty())
            return;
        // Mine only (the topic says so; the payload checked too).
        if (o.value(QStringLiteral("sc")).toString().compare(m_subscribedCall, Qt::CaseInsensitive) != 0)
            return;
        Report r;
        r.rxCall = o.value(QStringLiteral("rc")).toString().toUpper();
        r.rxGrid = o.value(QStringLiteral("rl")).toString();
        r.band = o.value(QStringLiteral("b")).toString();
        r.mode = o.value(QStringLiteral("md")).toString().toUpper();
        r.snr = o.value(QStringLiteral("rp")).toInt();
        r.freqHz = static_cast<qint64>(o.value(QStringLiteral("f")).toDouble());
        const qint64 t = static_cast<qint64>(o.value(QStringLiteral("t")).toDouble());
        r.time = t > 0 ? QDateTime::fromSecsSinceEpoch(t, QTimeZone::UTC) : QDateTime::currentDateTimeUtc();
        if (r.rxCall.isEmpty())
            return;
        const QDateTime oldest = QDateTime::currentDateTimeUtc().addSecs(-kKeepSec);
        m_reports.erase(std::remove_if(m_reports.begin(), m_reports.end(),
                                       [&oldest](const Report& x) { return x.time < oldest; }),
                        m_reports.end());
        m_reports.append(r);
        emit reportsChanged();
        break;
    }
    default:                            // PINGRESP, anything else
        break;
    }
}

QVector<PskHeardMe::Report> PskHeardMe::reports(int maxAgeSec, const QString& band, const QString& mode) const
{
    const QDateTime oldest = QDateTime::currentDateTimeUtc().addSecs(-maxAgeSec);
    QHash<QString, int> newest;          // receiver -> index in out
    QVector<Report> out;
    for (const Report& r : m_reports) {
        if (r.time < oldest)
            continue;
        if (!band.isEmpty() && r.band.compare(band, Qt::CaseInsensitive) != 0)
            continue;
        if (!mode.isEmpty() && r.mode.compare(mode, Qt::CaseInsensitive) != 0)
            continue;
        const auto it = newest.constFind(r.rxCall);
        if (it == newest.constEnd()) {
            newest.insert(r.rxCall, out.size());
            out.append(r);
        } else if (out.at(it.value()).time <= r.time) {
            out[it.value()] = r;
        }
    }
    return out;
}

void PskHeardMe::setState(const QString& s)
{
    if (s == m_state)
        return;
    m_state = s;
    emit stateChanged(s);
}

} // namespace AetherSDR
