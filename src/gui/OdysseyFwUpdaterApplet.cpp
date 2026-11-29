#include "OdysseyFwUpdaterApplet.h"

#include "core/AppSettings.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QRandomGenerator>
#include <QScrollBar>
#include <QSet>
#include <QThread>
#include <QTime>
#include <QUdpSocket>
#include <QVBoxLayout>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace AetherSDR {

namespace {

constexpr quint16 kPort      = 50000;
constexpr int     kPage      = 256;
constexpr int     kSlotPages = 8192;            // 2 MB per slot
constexpr int     kSlotBase[4] = {0, 8192, 16384, 24576};

constexpr int kCapRpd       = 0x01;
constexpr int kCapSafeRetx  = 0x02;
constexpr int kCapBcastWip  = 0x10;

// Timings of BootLoader 3.3 (flash: Winbond W25Q64JV).
constexpr int kMacMs = 500,  kMacTries = 5;
constexpr int kWipMs = 500,  kWipTries = 5;
constexpr int kErsPollMs  = 2000;
constexpr int kErsTotalMs = 75000;            // failure limit (typ. ~5 s)
constexpr int kWpdMs = 1000, kWpdTries = 3;   // bootloader 3.3
constexpr int kWpdLegacyMs = 2000;            // older: one request
constexpr int kRpdMs = 1000, kRpdTries = 3;
constexpr int kWriteAttempts = 2;             // erase + write + verify

struct Cancelled {};

struct DeviceError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Bytes 4..6 of the MAC reply: the bootloader's version text; byte 7 its
// capability bits -- trusted from 3.3 on, older ones are legacy (caps 0).
void parseVersion(const QByteArray& verBytes, quint8 capsByte, QString* version, int* caps)
{
    bool printable = !verBytes.isEmpty();
    for (char c : verBytes) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u >= 0x7F) { printable = false; break; }
    }
    if (!printable) {
        *version = QStringLiteral("3.2 or older");
        *caps = 0;
        return;
    }
    const QString text = QString::fromLatin1(verBytes).trimmed();
    *version = text;
    const int dot = text.indexOf(QLatin1Char('.'));
    bool okMajor = false;
    const int major = dot > 0 ? text.left(dot).toInt(&okMajor) : 0;
    QString minorDigits;
    for (QChar ch : text.mid(dot + 1))
        if (ch.isDigit()) minorDigits += ch;
    const int minor = minorDigits.isEmpty() ? 0 : minorDigits.toInt();
    if (dot <= 0 || !okMajor || major < 3 || (major == 3 && minor < 3)) {
        *caps = 0;
        return;
    }
    *caps = capsByte;
}

QString macToText(const QByteArray& mac)
{
    QStringList parts;
    for (char c : mac)
        parts << QStringLiteral("%1").arg(static_cast<uint>(static_cast<unsigned char>(c)), 2, 16,
                                         QLatin1Char('0')).toUpper();
    return parts.join(QLatin1Char(':'));
}

} // namespace

// ─────────────────────────────────────────────────────────────────────────────
//   Worker (its own thread)
// ─────────────────────────────────────────────────────────────────────────────

OdysseyFwWorker::OdysseyFwWorker(QObject* parent) : QObject(parent)
{
    m_sn = static_cast<quint8>(QRandomGenerator::global()->bounded(256));
}

OdysseyFwWorker::~OdysseyFwWorker() = default;

void OdysseyFwWorker::ensureSocket()
{
    if (m_sock)
        return;
    m_sock = new QUdpSocket(this);
    if (!m_sock->bind(QHostAddress::AnyIPv4, 0))
        throw DeviceError("cannot open a UDP socket");
    m_sock->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 1 << 20);
}

quint8 OdysseyFwWorker::nextSn()
{
    m_sn = static_cast<quint8>(m_sn + 1);
    return m_sn;
}

QByteArray OdysseyFwWorker::packet(const char* cmd, quint8 sn, int page,
                                   const QByteArray& tail, const QByteArray& data)
{
    QByteArray b(cmd, 3);
    b.append(static_cast<char>(sn));
    b.append(static_cast<char>((page >> 8) & 0xFF));
    b.append(static_cast<char>(page & 0xFF));
    b.append(QByteArray(32 - b.size() - tail.size(), '\0'));
    b.append(tail);
    b.append(data);
    return b;
}

void OdysseyFwWorker::drain()
{
    while (m_sock->hasPendingDatagrams())
        m_sock->receiveDatagram();
}

void OdysseyFwWorker::sendTo(const QByteArray& pkt, const QString& ip)
{
    m_sock->writeDatagram(pkt, QHostAddress(ip), kPort);
}

QByteArray OdysseyFwWorker::waitReply(const char* cmd, quint8 sn, int page, int timeoutMs,
                                      const QString& srcIp)
{
    QElapsedTimer t;
    t.start();
    while (true) {
        if (cancel.load())
            throw Cancelled{};
        const qint64 left = timeoutMs - t.elapsed();
        if (left <= 0)
            return {};
        if (!m_sock->hasPendingDatagrams())
            m_sock->waitForReadyRead(static_cast<int>(std::min<qint64>(left, 200)));
        while (m_sock->hasPendingDatagrams()) {
            const QNetworkDatagram d = m_sock->receiveDatagram();
            const QByteArray data = d.data();
            if (data.size() < 32 || d.senderPort() != kPort)
                continue;
            if (!srcIp.isEmpty()
                && QHostAddress(d.senderAddress().toIPv4Address()) != QHostAddress(srcIp))
                continue;
            if (data.left(3) != QByteArray(cmd, 3) || static_cast<quint8>(data[3]) != sn)
                continue;
            const int gotPage = (static_cast<quint8>(data[4]) << 8) | static_cast<quint8>(data[5]);
            if (page >= 0 && gotPage != page)
                continue;
            return data;
        }
    }
}

QByteArray OdysseyFwWorker::transact(const char* cmd, int page, const QByteArray& tail,
                                     const QByteArray& data, int timeoutMs, int tries)
{
    const quint8 sn = nextSn();
    const QByteArray pkt = packet(cmd, sn, page < 0 ? 0 : page, tail, data);
    drain();
    for (int n = 0; n < tries; ++n) {
        sendTo(pkt, m_ip);
        const QByteArray rep = waitReply(cmd, sn, page, timeoutMs, m_ip);
        if (!rep.isEmpty())
            return rep;
        if (n + 1 < tries)
            emit logLine(QStringLiteral("%1 SN=%2 page=%3: no reply, retry %4/%5")
                             .arg(QString::fromLatin1(cmd, 3)).arg(sn)
                             .arg(page < 0 ? QStringLiteral("-") : QString::number(page))
                             .arg(n + 1).arg(tries - 1));
    }
    throw DeviceError(QStringLiteral("%1: device did not answer")
                          .arg(QString::fromLatin1(cmd, 3)).toStdString());
}

QStringList OdysseyFwWorker::localIps()
{
    QStringList ips;
    for (const QHostAddress& a : QNetworkInterface::allAddresses()) {
        if (a.protocol() != QAbstractSocket::IPv4Protocol || a.isLoopback())
            continue;
        const QString s = a.toString();
        if (s.startsWith(QLatin1String("169.254.")))
            continue;
        ips << s;
    }
    ips.removeDuplicates();
    return ips;
}

// 255.255.255.255 leaves Windows only through the interface with the lowest
// metric (a VPN adapter may be that one): the /24 broadcast of every local
// interface goes too.
QStringList OdysseyFwWorker::broadcastTargets()
{
    QStringList t{QStringLiteral("255.255.255.255")};
    for (const QString& ip : localIps()) {
        QStringList p = ip.split(QLatin1Char('.'));
        p[3] = QStringLiteral("255");
        const QString b = p.join(QLatin1Char('.'));
        if (!t.contains(b))
            t << b;
    }
    return t;
}

void OdysseyFwWorker::connectTo(const QString& ip)
{
    cancel = false;
    try {
        ensureSocket();
        m_ip = ip;
        const QByteArray rep = transact("MAC", -1, {}, {}, kMacMs, kMacTries);
        QString version;
        int caps = 0;
        parseVersion(rep.mid(4, 3), static_cast<quint8>(rep[7]), &version, &caps);
        m_caps = caps;
        const QString mac = macToText(rep.mid(26, 6));
        emit connected(mac, version, caps);
        emit finished(QStringLiteral("connect"), true,
                      QStringLiteral("MAC %1, bootloader %2").arg(mac, version));
    } catch (const Cancelled&) {
        emit finished(QStringLiteral("connect"), false, QStringLiteral("cancelled"));
    } catch (const std::exception& e) {
        emit finished(QStringLiteral("connect"), false, QString::fromStdString(e.what()));
    }
}

// Broadcast MAC (3.3 answers to the PC's own MAC / IP, so a board with a
// static IP in another subnet is found too); 3.2 and older take only frames
// to their own address: a unicast MAC to every address of the PC's own /24
// networks and to the default 192.168.2.160.
void OdysseyFwWorker::discover()
{
    cancel = false;
    try {
        ensureSocket();
        const quint8 sn = nextSn();
        const QByteArray pkt = packet("MAC", sn, 0);
        drain();
        for (const QString& t : broadcastTargets())
            sendTo(pkt, t);
        const QStringList own = localIps();
        QSet<QString> sweep{QStringLiteral("192.168.2.160")};
        for (const QString& ip : own) {
            const QStringList p = ip.split(QLatin1Char('.'));
            for (int h = 1; h < 255; ++h)
                sweep.insert(QStringLiteral("%1.%2.%3.%4").arg(p[0], p[1], p[2]).arg(h));
        }
        for (const QString& ip : own)
            sweep.remove(ip);
        for (const QString& t : std::as_const(sweep))
            sendTo(pkt, t);
        QElapsedTimer t;
        t.start();
        int found = 0;
        QSet<QString> seen;
        while (t.elapsed() < 2500) {
            if (cancel.load())
                throw Cancelled{};
            m_sock->waitForReadyRead(100);
            while (m_sock->hasPendingDatagrams()) {
                const QNetworkDatagram d = m_sock->receiveDatagram();
                const QByteArray data = d.data();
                if (data.size() < 32 || d.senderPort() != kPort || data.left(3) != "MAC"
                    || static_cast<quint8>(data[3]) != sn)
                    continue;
                const QString ip = QHostAddress(d.senderAddress().toIPv4Address()).toString();
                if (seen.contains(ip))
                    continue;
                seen.insert(ip);
                QString version;
                int caps = 0;
                parseVersion(data.mid(4, 3), static_cast<quint8>(data[7]), &version, &caps);
                const QByteArray mac = data.mid(26, 6);
                emit boardFound(ip, macToText(mac), version, caps, mac);
                ++found;
            }
        }
        emit finished(QStringLiteral("discover"), found > 0,
                      found > 0 ? QStringLiteral("Found %1 device(s).").arg(found)
                                : QStringLiteral("Nothing found. A bootloader 3.2 is found only in the PC's "
                                                 "subnet or at 192.168.2.160; check the firewall."));
    } catch (const Cancelled&) {
        emit finished(QStringLiteral("discover"), false, QStringLiteral("cancelled"));
    } catch (const std::exception& e) {
        emit finished(QStringLiteral("discover"), false, QString::fromStdString(e.what()));
    }
}

void OdysseyFwWorker::writeIp(const QString& newIp)
{
    cancel = false;
    try {
        ensureSocket();
        const quint32 a = QHostAddress(newIp).toIPv4Address();
        QByteArray tail;
        for (int s = 24; s >= 0; s -= 8)
            tail.append(static_cast<char>((a >> s) & 0xFF));
        transact("WIP", -1, tail, {}, kWipMs, kWipTries);
        emit finished(QStringLiteral("write_ip"), true, QStringLiteral("IP written."));
    } catch (const Cancelled&) {
        emit finished(QStringLiteral("write_ip"), false, QStringLiteral("cancelled"));
    } catch (const std::exception& e) {
        emit finished(QStringLiteral("write_ip"), false, QString::fromStdString(e.what()));
    }
}

// Bootloader 3.3: the static IP of the board with this MAC, from any subnet
// (WIP to the broadcast, the MAC in bytes 22..27, the IP in 28..31).
void OdysseyFwWorker::writeIpBroadcast(const QByteArray& mac, const QString& newIp)
{
    cancel = false;
    try {
        ensureSocket();
        const quint32 a = QHostAddress(newIp).toIPv4Address();
        QByteArray ipb;
        for (int s = 24; s >= 0; s -= 8)
            ipb.append(static_cast<char>((a >> s) & 0xFF));
        const quint8 sn = nextSn();
        const QByteArray pkt = packet("WIP", sn, 0, mac + ipb);
        drain();
        for (int n = 0; n < kWipTries; ++n) {
            for (const QString& t : broadcastTargets())
                sendTo(pkt, t);
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < kWipMs) {
                const QByteArray rep = waitReply("WIP", sn, -1,
                                                 static_cast<int>(kWipMs - t.elapsed()), QString());
                if (!rep.isEmpty() && rep.mid(28, 4) == ipb) {
                    emit finished(QStringLiteral("write_ip"), true, QStringLiteral("IP written."));
                    return;
                }
            }
        }
        throw DeviceError("WIP: device did not answer");
    } catch (const Cancelled&) {
        emit finished(QStringLiteral("write_ip"), false, QStringLiteral("cancelled"));
    } catch (const std::exception& e) {
        emit finished(QStringLiteral("write_ip"), false, QString::fromStdString(e.what()));
    }
}

void OdysseyFwWorker::reset()
{
    try {
        ensureSocket();
        drain();
        sendTo(packet("RES", 0, 0), m_ip);
    } catch (const std::exception&) {
    }
}

// Bootloader 3.3: the request repeated every 2 s (a busy FPGA ignores the
// repeats and acknowledges a finished erase again); older: one request.
double OdysseyFwWorker::eraseSlot(int slot)
{
    const int page = kSlotBase[slot];
    const quint8 sn = nextSn();
    const QByteArray pkt = packet("ERS", sn, page);
    drain();
    QElapsedTimer t;
    t.start();
    if (m_caps & kCapSafeRetx) {
        while (t.elapsed() < kErsTotalMs) {
            sendTo(pkt, m_ip);
            if (!waitReply("ERS", sn, page, kErsPollMs, m_ip).isEmpty())
                return t.elapsed() / 1000.0;
            emit logLine(QStringLiteral("erase: %1 s ...").arg(t.elapsed() / 1000));
        }
    } else {
        sendTo(pkt, m_ip);
        if (!waitReply("ERS", sn, page, kErsTotalMs, m_ip).isEmpty())
            return t.elapsed() / 1000.0;
    }
    throw DeviceError(QStringLiteral("erase: device did not answer within %1 s")
                          .arg(kErsTotalMs / 1000).toStdString());
}

// Retransmission only with 3.3 (it answers a duplicate without programming
// again); an older bootloader would see two requests cancel each other.
void OdysseyFwWorker::writePage(int page, const QByteArray& data)
{
    if (m_caps & kCapSafeRetx)
        transact("WPD", page, {}, data, kWpdMs, kWpdTries);
    else
        transact("WPD", page, {}, data, kWpdLegacyMs, 1);
}

QByteArray OdysseyFwWorker::readPage(int page)
{
    const QByteArray rep = transact("RPD", page, {}, {}, kRpdMs, kRpdTries);
    if (rep.size() < 32 + kPage)
        throw DeviceError("RPD: short reply");
    return rep.mid(32, kPage);
}

QString OdysseyFwWorker::verifyRange(int slot, const QByteArray& image, int p0, int p1)
{
    const int pages = image.size() / kPage;
    const int base = kSlotBase[slot];
    QElapsedTimer t;
    t.start();
    for (int i = 0; i < pages; ++i) {
        const QByteArray got = readPage(base + i);
        const QByteArray want = image.mid(i * kPage, kPage);
        if (got != want) {
            int first = -1, count = 0;
            for (int k = 0; k < kPage; ++k) {
                if (got[k] != want[k]) {
                    if (first < 0) first = k;
                    ++count;
                }
            }
            throw DeviceError(QStringLiteral("VERIFY FAILED at page %1 (slot offset 0x%2), %3 byte(s) differ.\n"
                                             "Write the slot again.")
                                  .arg(base + i).arg(i * kPage + first, 6, 16, QLatin1Char('0'))
                                  .arg(count).toStdString());
        }
        if (i % 32 == 0 || i == pages - 1) {
            emit progress(p0 + (p1 - p0) * (i + 1) / pages);
            emit status(QStringLiteral("Verifying slot %1: page %2 / %3").arg(slot).arg(i + 1).arg(pages));
        }
    }
    emit logLine(QStringLiteral("slot %1 verified, %2 pages, %3 s").arg(slot).arg(pages)
                     .arg(t.elapsed() / 1000.0, 0, 'f', 1));
    return QStringLiteral("Slot %1 matches the file.").arg(slot);
}

QString OdysseyFwWorker::writeOnce(int slot, const QByteArray& image, bool verify)
{
    const int pages = image.size() / kPage;
    const int base = kSlotBase[slot];
    emit status(QStringLiteral("Erasing slot %1 ...").arg(slot));
    emit progress(0);
    const double te = eraseSlot(slot);
    emit logLine(QStringLiteral("slot %1 erased in %2 s").arg(slot).arg(te, 0, 'f', 1));
    const int wEnd = verify ? 70 : 100;
    QElapsedTimer t;
    t.start();
    int written = 0;
    const QByteArray blank(kPage, '\xFF');
    for (int i = 0; i < pages; ++i) {
        const QByteArray chunk = image.mid(i * kPage, kPage);
        if (chunk != blank) {            // all 0xFF: the slot is erased already
            writePage(base + i, chunk);
            ++written;
        }
        if (i % 32 == 0 || i == pages - 1) {
            emit progress(2 + (wEnd - 2) * (i + 1) / pages);
            emit status(QStringLiteral("Writing slot %1: page %2 / %3").arg(slot).arg(i + 1).arg(pages));
        }
    }
    emit logLine(QStringLiteral("%1 pages written (%2 skipped as blank) in %3 s")
                     .arg(written).arg(pages - written).arg(t.elapsed() / 1000.0, 0, 'f', 1));
    if (verify) {
        verifyRange(slot, image, wEnd, 100);
        return QStringLiteral("Firmware written to slot %1 and verified.").arg(slot);
    }
    return QStringLiteral("Firmware written to slot %1.").arg(slot);
}

void OdysseyFwWorker::writeFirmware(int slot, const QByteArray& image, bool verify)
{
    cancel = false;
    try {
        ensureSocket();
        for (int attempt = 0; attempt < kWriteAttempts; ++attempt) {
            try {
                const QString msg = writeOnce(slot, image, verify);
                emit finished(QStringLiteral("write"), true, msg);
                return;
            } catch (const DeviceError& e) {
                if (attempt == kWriteAttempts - 1)
                    throw;
                emit logLine(QStringLiteral("%1 -> retrying from the erase").arg(QString::fromStdString(e.what())));
                QThread::msleep(1000);
            }
        }
    } catch (const Cancelled&) {
        emit finished(QStringLiteral("write"), false, QStringLiteral("cancelled"));
    } catch (const std::exception& e) {
        emit finished(QStringLiteral("write"), false, QString::fromStdString(e.what()));
    }
}

void OdysseyFwWorker::verifyFirmware(int slot, const QByteArray& image)
{
    cancel = false;
    try {
        ensureSocket();
        const QString msg = verifyRange(slot, image, 0, 100);
        emit finished(QStringLiteral("verify"), true, msg);
    } catch (const Cancelled&) {
        emit finished(QStringLiteral("verify"), false, QStringLiteral("cancelled"));
    } catch (const std::exception& e) {
        emit finished(QStringLiteral("verify"), false, QString::fromStdString(e.what()));
    }
}

// ─────────────────────────────────────────────────────────────────────────────
//   Applet
// ─────────────────────────────────────────────────────────────────────────────

OdysseyFwUpdaterApplet::OdysseyFwUpdaterApplet(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("odysseyFwUpdaterApplet"));
    auto& st = AppSettings::instance();

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(4, 4, 4, 4);
    root->setSpacing(4);

    // Device
    auto* dev = new QGroupBox(QStringLiteral("Device"), this);
    auto* devLay = new QGridLayout(dev);
    devLay->setContentsMargins(6, 4, 6, 4);
    devLay->addWidget(new QLabel(QStringLiteral("IP:"), dev), 0, 0);
    m_ipEdit = new QLineEdit(st.value(QStringLiteral("OdysseyFwIp"), QStringLiteral("192.168.2.160")).toString(), dev);
    devLay->addWidget(m_ipEdit, 0, 1, 1, 2);
    m_connectBtn = new QPushButton(QStringLiteral("Connect"), dev);
    m_discoverBtn = new QPushButton(QStringLiteral("Discover"), dev);
    devLay->addWidget(m_connectBtn, 1, 1);
    devLay->addWidget(m_discoverBtn, 1, 2);
    m_info = new QLabel(QStringLiteral("Put the radio in bootloader mode, then Connect."), dev);
    m_info->setWordWrap(true);
    devLay->addWidget(m_info, 2, 0, 1, 3);
    root->addWidget(dev);

    // Change IP
    auto* ipg = new QGroupBox(QStringLiteral("Change IP"), this);
    auto* ipLay = new QHBoxLayout(ipg);
    ipLay->setContentsMargins(6, 4, 6, 4);
    ipLay->addWidget(new QLabel(QStringLiteral("New IP:"), ipg));
    m_newIpEdit = new QLineEdit(m_ipEdit->text(), ipg);
    ipLay->addWidget(m_newIpEdit, 1);
    m_writeIpBtn = new QPushButton(QStringLiteral("Write IP"), ipg);
    ipLay->addWidget(m_writeIpBtn);
    root->addWidget(ipg);

    // Firmware
    auto* fw = new QGroupBox(QStringLiteral("Firmware"), this);
    auto* fwLay = new QGridLayout(fw);
    fwLay->setContentsMargins(6, 4, 6, 4);
    m_slots = new QButtonGroup(this);
    auto* slotRow = new QHBoxLayout;
    for (int s = 0; s < 4; ++s) {
        auto* rb = new QRadioButton(s == 0 ? QStringLiteral("0 (BL)") : QString::number(s), fw);
        rb->setToolTip(s == 0 ? QStringLiteral("Slot 0 holds the bootloader itself")
                              : QStringLiteral("Slot %1: radio firmware").arg(s));
        m_slots->addButton(rb, s);
        slotRow->addWidget(rb);
        if (s == 1)
            rb->setChecked(true);
    }
    fwLay->addWidget(new QLabel(QStringLiteral("Slot:"), fw), 0, 0);
    fwLay->addLayout(slotRow, 0, 1, 1, 2);
    m_fileEdit = new QLineEdit(fw);
    m_fileEdit->setPlaceholderText(QStringLiteral("*.rbf file"));
    m_browseBtn = new QPushButton(QStringLiteral("Browse"), fw);
    fwLay->addWidget(m_fileEdit, 1, 0, 1, 2);
    fwLay->addWidget(m_browseBtn, 1, 2);
    m_verifyCheck = new QCheckBox(QStringLiteral("Verify after writing"), fw);
    m_verifyCheck->setChecked(true);
    fwLay->addWidget(m_verifyCheck, 2, 0, 1, 3);
    m_writeBtn = new QPushButton(QStringLiteral("Write FW"), fw);
    m_verifyBtn = new QPushButton(QStringLiteral("Verify only"), fw);
    fwLay->addWidget(m_writeBtn, 3, 1);
    fwLay->addWidget(m_verifyBtn, 3, 2);
    root->addWidget(fw);

    // Progress, status, buttons
    m_progress = new QProgressBar(this);
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    root->addWidget(m_progress);
    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    root->addWidget(m_status);
    auto* btnRow = new QHBoxLayout;
    m_cancelBtn = new QPushButton(QStringLiteral("Cancel"), this);
    m_resetBtn = new QPushButton(QStringLiteral("Reset device"), this);
    btnRow->addWidget(m_cancelBtn);
    btnRow->addWidget(m_resetBtn);
    root->addLayout(btnRow);
    m_log = new QPlainTextEdit(this);
    m_log->setReadOnly(true);
    m_log->setMinimumHeight(90);
    m_log->setMaximumBlockCount(2000);
    root->addWidget(m_log, 1);

    // Worker thread
    m_thread = new QThread(this);
    m_thread->setObjectName(QStringLiteral("OdysseyFwUpdater"));
    m_worker = new OdysseyFwWorker;
    m_worker->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread->start();

    connect(m_worker, &OdysseyFwWorker::logLine, this, &OdysseyFwUpdaterApplet::appendLog);
    connect(m_worker, &OdysseyFwWorker::status, m_status, &QLabel::setText);
    connect(m_worker, &OdysseyFwWorker::progress, m_progress, &QProgressBar::setValue);
    connect(m_worker, &OdysseyFwWorker::finished, this, &OdysseyFwUpdaterApplet::onFinished);
    connect(m_worker, &OdysseyFwWorker::connected, this,
            [this](const QString& mac, const QString& version, int caps) {
        m_caps = caps;
        QStringList feat;
        if (caps & kCapRpd) feat << QStringLiteral("verify");
        if (caps & kCapSafeRetx) feat << QStringLiteral("safe retry");
        if (!caps) feat << QStringLiteral("legacy mode - consider updating the bootloader");
        m_info->setText(QStringLiteral("Found: MAC %1, bootloader %2 (%3)").arg(mac, version, feat.join(QStringLiteral(", "))));
        m_verifyCheck->setEnabled(caps & kCapRpd);
        if (!(caps & kCapRpd))
            m_verifyCheck->setChecked(false);
    });
    connect(m_worker, &OdysseyFwWorker::boardFound, this,
            [this](const QString& ip, const QString& macText, const QString& version, int caps,
                   const QByteArray& mac) {
        OdysseyBoard b;
        b.macText = macText;
        b.version = version;
        b.caps = caps;
        b.mac = mac;
        m_found.insert(ip, b);
        appendLog(QStringLiteral("found %1   MAC %2   bootloader %3").arg(ip, macText, version));
    });

    connect(m_connectBtn, &QPushButton::clicked, this, [this] {
        const QString ip = m_ipEdit->text().trimmed();
        if (!validIp(ip)) {
            QMessageBox::warning(this, QStringLiteral("IP"), QStringLiteral("Enter an address like 192.168.2.160"));
            return;
        }
        m_status->setText(QStringLiteral("Connecting to %1 ...").arg(ip));
        setBusy(true);
        OdysseyFwWorker* w = m_worker;
        QMetaObject::invokeMethod(w, [w, ip] { w->connectTo(ip); }, Qt::QueuedConnection);
    });
    connect(m_discoverBtn, &QPushButton::clicked, this, [this] {
        m_status->setText(QStringLiteral("Searching ..."));
        m_found.clear();
        setBusy(true);
        OdysseyFwWorker* w = m_worker;
        QMetaObject::invokeMethod(w, [w] { w->discover(); }, Qt::QueuedConnection);
    });
    connect(m_writeIpBtn, &QPushButton::clicked, this, [this] {
        const QString ip = m_newIpEdit->text().trimmed();
        if (!validIp(ip) || ip == QLatin1String("0.0.0.0") || ip == QLatin1String("255.255.255.255")) {
            QMessageBox::warning(this, QStringLiteral("IP"), QStringLiteral("Enter an address like 192.168.2.160"));
            return;
        }
        OdysseyFwWorker* w = m_worker;
        if (m_connected) {
            setBusy(true);
            QMetaObject::invokeMethod(w, [w, ip] { w->writeIp(ip); }, Qt::QueuedConnection);
            return;
        }
        const auto it = m_found.constFind(m_ipEdit->text().trimmed());
        if (it == m_found.cend() || !(it->caps & kCapBcastWip)) {
            QMessageBox::warning(this, QStringLiteral("Write IP"),
                                 QStringLiteral("Connect to the device, or find it with Discover first."));
            return;
        }
        if (QMessageBox::question(this, QStringLiteral("Write IP"),
                                  QStringLiteral("Change the IP of the board\nMAC %1  (%2)\nto %3 ?")
                                      .arg(it->macText, m_ipEdit->text().trimmed(), ip))
            != QMessageBox::Yes)
            return;
        const QByteArray mac = it->mac;
        setBusy(true);
        QMetaObject::invokeMethod(w, [w, mac, ip] { w->writeIpBroadcast(mac, ip); }, Qt::QueuedConnection);
    });
    connect(m_browseBtn, &QPushButton::clicked, this, [this] {
        const QString dir = AppSettings::instance().value(QStringLiteral("OdysseyFwDir"), QDir::homePath()).toString();
        const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Select file"), dir,
                                                          QStringLiteral("rbf files (*.rbf);;all files (*.*)"));
        if (path.isEmpty())
            return;
        m_fileEdit->setText(path);
        AppSettings::instance().setValue(QStringLiteral("OdysseyFwDir"), QFileInfo(path).absolutePath());
        AppSettings::instance().save();
    });
    connect(m_writeBtn, &QPushButton::clicked, this, [this] {
        const int slot = m_slots->checkedId();
        QByteArray image;
        if (!loadImage(slot, &image))
            return;
        if (slot == 0
            && QMessageBox::warning(this, QStringLiteral("Slot 0"),
                                    QStringLiteral("You are going to overwrite the BOOTLOADER itself.\n\n"
                                                   "If this is interrupted (power, cable) the radio can only be\n"
                                                   "recovered with a JTAG programmer.\n\nContinue?"),
                                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
                   != QMessageBox::Yes)
            return;
        const bool verify = m_verifyCheck->isChecked() && (m_caps & kCapRpd);
        setBusy(true);
        OdysseyFwWorker* w = m_worker;
        QMetaObject::invokeMethod(w, [w, slot, image, verify] { w->writeFirmware(slot, image, verify); },
                                  Qt::QueuedConnection);
    });
    connect(m_verifyBtn, &QPushButton::clicked, this, [this] {
        const int slot = m_slots->checkedId();
        QByteArray image;
        if (!loadImage(slot, &image))
            return;
        setBusy(true);
        OdysseyFwWorker* w = m_worker;
        QMetaObject::invokeMethod(w, [w, slot, image] { w->verifyFirmware(slot, image); },
                                  Qt::QueuedConnection);
    });
    // ANAN fork build 903: after a successful write Cancel stays lit and
    // closes that job (clears the progress) without resetting the radio.
    connect(m_cancelBtn, &QPushButton::clicked, this, [this] {
        if (m_busy) {
            m_worker->cancel = true;
            return;
        }
        m_writeDone = false;
        m_progress->setValue(0);
        m_status->setText(QStringLiteral("Done. The device was not reset."));
        setBusy(false);
    });
    connect(m_resetBtn, &QPushButton::clicked, this, [this] {
        OdysseyFwWorker* w = m_worker;
        QMetaObject::invokeMethod(w, [w] { w->reset(); }, Qt::QueuedConnection);
        m_status->setText(QStringLiteral("Reset command sent."));
        m_writeDone = false;
        setBusy(false);
        setConnected(false);
    });

    setBusy(false);
    setConnected(false);
}

OdysseyFwUpdaterApplet::~OdysseyFwUpdaterApplet()
{
    if (m_worker)
        m_worker->cancel = true;
    m_thread->quit();
    m_thread->wait(3000);
}

void OdysseyFwUpdaterApplet::appendLog(const QString& text)
{
    m_log->appendPlainText(QTime::currentTime().toString(QStringLiteral("HH:mm:ss ")) + text);
    m_log->verticalScrollBar()->setValue(m_log->verticalScrollBar()->maximum());
}

bool OdysseyFwUpdaterApplet::validIp(const QString& s) const
{
    const QStringList p = s.trimmed().split(QLatin1Char('.'));
    if (p.size() != 4)
        return false;
    for (const QString& x : p) {
        bool ok = false;
        const int v = x.toInt(&ok);
        if (!ok || v < 0 || v > 255)
            return false;
    }
    return true;
}

bool OdysseyFwUpdaterApplet::loadImage(int slot, QByteArray* image)
{
    const QString path = m_fileEdit->text().trimmed();
    const QString name = QFileInfo(path).fileName();
    const bool isBl = name.toLower().startsWith(QLatin1String("bootloader"));
    auto fail = [this](const QString& msg) {
        QMessageBox::warning(this, QStringLiteral("File"), msg);
        return false;
    };
    if (slot == 0 && !isBl)
        return fail(QStringLiteral("Slot 0 holds the bootloader.\nPlease select a Bootloader*.rbf file."));
    if (slot != 0 && isBl)
        return fail(QStringLiteral("Slots 1-3 hold radio firmware.\nA Bootloader file cannot be written there."));
    QFile f(path);
    if (path.isEmpty() || !f.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("Cannot open the file."));
    QByteArray rbf = f.readAll();
    if (rbf.size() < 64 * 1024)
        return fail(QStringLiteral("The file is too small (%1 bytes) for an EP4CE55 configuration.").arg(rbf.size()));
    if (rbf.size() > kSlotPages * kPage)
        return fail(QStringLiteral("The file is too big for a 2 MB slot (%1 bytes).").arg(rbf.size()));
    if (rbf.size() % kPage)
        rbf.append(QByteArray(kPage - rbf.size() % kPage, '\xFF'));
    *image = rbf;
    return true;
}

QSize OdysseyFwUpdaterApplet::sizeHint() const
{
    const QSize h = QWidget::sizeHint();
    return QSize(std::max(h.width(), 640), h.height());
}

void OdysseyFwUpdaterApplet::setBusy(bool busy)
{
    m_busy = busy;
    if (busy)
        m_writeDone = false;
    m_connectBtn->setEnabled(!busy);
    m_discoverBtn->setEnabled(!busy);
    m_cancelBtn->setEnabled(busy || m_writeDone);
    setConnected(m_connected);
}

void OdysseyFwUpdaterApplet::setConnected(bool on)
{
    m_connected = on;
    const bool en = on && !m_busy;
    m_writeBtn->setEnabled(en);
    m_verifyBtn->setEnabled(en && (m_caps & kCapRpd));
    m_resetBtn->setEnabled(en);
    // Write IP: connected, or a found board that takes it by broadcast.
    bool bcast = false;
    for (const OdysseyBoard& b : std::as_const(m_found))
        bcast = bcast || (b.caps & kCapBcastWip);
    m_writeIpBtn->setEnabled(!m_busy && (on || bcast));
}

void OdysseyFwUpdaterApplet::onFinished(const QString& job, bool ok, const QString& message)
{
    m_busy = false;
    if (job == QLatin1String("connect")) {
        setBusy(false);
        setConnected(ok);
        if (ok) {
            AppSettings::instance().setValue(QStringLiteral("OdysseyFwIp"), m_ipEdit->text().trimmed());
            AppSettings::instance().save();
            m_status->setText(QStringLiteral("Connected."));
        } else {
            m_info->setText(QStringLiteral("Device not found: %1").arg(message));
            m_status->setText(QString());
            if (message != QLatin1String("cancelled"))
                QMessageBox::warning(this, QStringLiteral("Connect"),
                                     QStringLiteral("Device was not found.\n\nCheck the IP address, the cable and that the radio\n"
                                                    "is in bootloader mode. \"Discover\" can find it.\n\n%1").arg(message));
        }
        return;
    }
    setBusy(false);
    if (job == QLatin1String("discover")) {
        if (ok && !m_found.isEmpty()) {
            QStringList ips = m_found.keys();
            std::sort(ips.begin(), ips.end());
            m_ipEdit->setText(ips.first());
            m_status->setText(QStringLiteral("Found %1 device(s). Connect (same subnet) or Write IP (any subnet).")
                                  .arg(m_found.size()));
        } else {
            m_status->setText(message);
        }
        setConnected(m_connected);
        return;
    }
    if (!ok) {
        m_status->setText(QStringLiteral("ERROR: %1").arg(message));
        appendLog(QStringLiteral("ERROR: %1").arg(message));
        if (message != QLatin1String("cancelled"))
            QMessageBox::critical(this, QStringLiteral("Error"), message);
        return;
    }
    m_status->setText(message);
    appendLog(message);
    if (job == QLatin1String("write_ip")) {
        m_found.clear();
        m_ipEdit->setText(m_newIpEdit->text().trimmed());
        AppSettings::instance().setValue(QStringLiteral("OdysseyFwIp"), m_ipEdit->text());
        AppSettings::instance().save();
        setConnected(false);
        QMessageBox::information(this, QStringLiteral("Write IP"),
                                 QStringLiteral("The new IP address was written.\n"
                                                "Adjust the PC Ethernet settings if needed, then Connect again."));
    } else if (job == QLatin1String("write")) {
        // ANAN fork build 903 (operator, 29.11: "Cancel and Reset must become
        // active after a successful write, and the message window is not
        // needed then"): no question box -- Reset device (start the new
        // firmware) and Cancel (leave the radio as it is) are both lit.
        m_writeDone = true;
        m_status->setText(message + QStringLiteral("  Press Reset device to start it."));
        setBusy(false);
    }
}

} // namespace AetherSDR
