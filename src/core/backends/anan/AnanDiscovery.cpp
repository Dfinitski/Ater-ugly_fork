#include "core/backends/anan/AnanDiscovery.h"

#include "core/AppSettings.h"
#include "core/ForkDataDir.h"   // build 1079: the split identities file
#include "core/LogManager.h"   // lcDiscovery
#include "core/backends/anan/P2Protocol.h"
#include "core/backends/anan/AnanForcedModel.h"
#include "core/backends/anan/P1Protocol.h"
#include "core/backends/anan/AnanRoute.h"
#include "core/backends/hl2/MetisProtocol.h"
#include "core/backends/micron/MicronUsb.h"   // MicronSDR branch, build 921

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QNetworkDatagram>
#include <QStandardPaths>
#include <QStringList>
#include <QTimer>
#include <QUdpSocket>

#include <utility>

#ifdef Q_OS_WIN
// winsock2.h pulls in windows.h, whose min/max function-like macros otherwise
// clobber std::min/std::max at their use sites (MSVC error C2589).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#else
#include <sys/socket.h>
#endif

namespace AetherSDR::anan {

namespace {

// QUdpSocket does not enable SO_BROADCAST itself; set it on the native handle
// so the discovery datagram reaches the subnet broadcast address.
void enableBroadcast(QUdpSocket& s) noexcept
{
    const qintptr fd = s.socketDescriptor();
    if (fd < 0)
        return;
    const int on = 1;
#ifdef Q_OS_WIN
    ::setsockopt(static_cast<SOCKET>(fd), SOL_SOCKET, SO_BROADCAST,
                 reinterpret_cast<const char*>(&on), sizeof(on));
#else
    ::setsockopt(static_cast<int>(fd), SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
#endif
}

// Every address entry on an interface that is actually carrying traffic.
// NOT testable, which is why it is the only part of the sweep that lives here:
// QNetworkInterface has no public constructor to synthesise one with. The flag
// test is the same one NetworkPathResolver::enumerateIpv4Candidates() applies,
// minus its IsLoopBack check -- broadcastTargets() drops loopback by address,
// which also catches a loopback address on an interface not flagged as one.
QList<QNetworkAddressEntry> liveAddressEntries()
{
    QList<QNetworkAddressEntry> entries;
    for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
        const auto flags = iface.flags();
        if (!(flags & QNetworkInterface::IsUp) || !(flags & QNetworkInterface::IsRunning))
            continue;
        entries.append(iface.addressEntries());
    }
    return entries;
}

constexpr char kIdentityFeature[] = "Identity";
constexpr char kNicknameField[] = "nickname";

// How a probe target reads in the log. The global broadcast is named, not
// printed: the log file keeps only an address's last octet, and
// 255.255.255.255 would read like any /24's directed broadcast.
QString targetName(const QHostAddress& target)
{
    return target == QHostAddress(QHostAddress::Broadcast)
               ? QStringLiteral("the global broadcast")
               : target.toString();
}

}  // namespace

void AnanDiscoveryLog::bindFailed(const QString& error)
{
    if (m_bindFailureReported) {
        return;   // already reported, and no bind has succeeded since
    }
    m_bindFailureReported = true;
    qCWarning(lcDiscovery).noquote()
        << QStringLiteral("ANAN discovery: cannot bind a UDP socket: %1").arg(error);
}

void AnanDiscoveryLog::bindSucceeded()
{
    m_bindFailureReported = false;
}

void AnanDiscoveryLog::targetsListed(const QList<QHostAddress>& targets)
{
    // broadcastTargets() puts the global broadcast first; anything after it
    // is a subnet's directed broadcast.
    if (targets.size() > 1) {
        m_noSubnetReported = false;
    } else if (!m_noSubnetReported) {
        m_noSubnetReported = true;
        qCWarning(lcDiscovery).noquote()
            << QStringLiteral("ANAN discovery: no IPv4 interface has a broadcast address; probing the global broadcast only");
    }
}

void AnanDiscoveryLog::sendFailed(const QHostAddress& target, const QString& error)
{
    const QString key = target.toString();
    if (m_sendFailures.contains(key)) {
        return;   // already reported, and no probe has left for it since
    }
    m_sendFailures.insert(key);
    qCWarning(lcDiscovery).noquote()
        << QStringLiteral("ANAN discovery: cannot send a probe to %1: %2")
               .arg(targetName(target), error);
}

void AnanDiscoveryLog::sendSucceeded(const QHostAddress& target)
{
    const QString key = target.toString();
    m_sendFailures.remove(key);
    m_sentTargets.insert(key);
}

void AnanDiscoveryLog::replyListed()
{
    m_answered = true;
}

void AnanDiscoveryLog::sweepClosed()
{
    // Both marks belong to the sweep being closed, answered or not.
    const int sentTo = static_cast<int>(std::exchange(m_sentTargets, {}).size());
    if (std::exchange(m_answered, false)) {
        m_silentSweeps = 0;
        return;
    }
    if (sentTo == 0) {
        return;   // nothing was asked, so nothing went unanswered
    }
    if (++m_silentSweeps != kSilentSweepsBeforeNotice) {
        return;
    }
    // Info, not a warning: every install looks for an ANAN, and most have none.
    qCInfo(lcDiscovery).noquote()
        << QStringLiteral("ANAN discovery: no ANAN answered %1 sweeps to %2 %3")
               .arg(kSilentSweepsBeforeNotice)
               .arg(sentTo)
               .arg(sentTo == 1 ? QStringLiteral("address")
                                : QStringLiteral("addresses"));
}

void AnanDiscoveryLog::reset()
{
    *this = AnanDiscoveryLog{};
}

QList<QHostAddress> AnanDiscovery::broadcastTargets(
    const QList<QNetworkAddressEntry>& entries)
{
    // The global broadcast goes first and unconditionally -- see this function's
    // declaration comment for why it is kept rather than replaced.
    QList<QHostAddress> targets{QHostAddress(QHostAddress::Broadcast)};
    for (const QNetworkAddressEntry& entry : entries) {
        const QHostAddress broadcast = entry.broadcast();
        // Protocol 2 discovery is IPv4-only; absent broadcast addresses are
        // not valid datagram destinations.
        if (broadcast.isNull() || broadcast.protocol() != QAbstractSocket::IPv4Protocol) {
            continue;
        }
        // /31 and /32 links have no broadcast domain. Qt can still synthesize
        // ip | ~netmask for them, including this host's own address for a /32.
        if (entry.prefixLength() >= 31) {
            continue;
        }
        // The loopback subnet broadcasts to this host only; the radio is not
        // there, and p2app on the same machine would be a different setup.
        if (entry.ip().isLoopback())
            continue;
        if (!targets.contains(broadcast))
            targets.append(broadcast);
    }
    return targets;
}

QString AnanDiscovery::modelName(std::uint8_t boardId)
{
    // Build 267: the forcedly assigned type when there is one.
    return QString::fromLatin1(modelTraits(effectiveModelFor(boardId, false)).key);
}

QString AnanDiscovery::stableSerial(const std::array<std::uint8_t, 6>& mac, std::uint8_t boardId)
{
    std::array<std::uint8_t, 6> id{mac[0], mac[1], mac[2], 0, 0, boardId};
    return macToSerial(id);
}

namespace {
// Build 1079: one file for every profile of the fork.
QString splitIdentitiesPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
           + AetherSDR::forkDataDir() + QStringLiteral("/split-radio-identities.txt");
}

QStringList readSplitIdentities()
{
    QFile f(splitIdentitiesPath());
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    QStringList out;
    const QList<QByteArray> lines = f.readAll().split('\n');
    for (const QByteArray& line : lines) {
        const QString s = QString::fromLatin1(line).trimmed();
        if (!s.isEmpty())
            out << s;
    }
    return out;
}
} // namespace

bool AnanDiscovery::identityIsSplit(const QString& baseSerial)
{
    return !baseSerial.isEmpty() && readSplitIdentities().contains(baseSerial);
}

void AnanDiscovery::markIdentitySplit(const QString& baseSerial)
{
    if (baseSerial.isEmpty() || identityIsSplit(baseSerial))
        return;
    const QString path = splitIdentitiesPath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::Append | QIODevice::Text)) {
        f.write(baseSerial.toLatin1());
        f.write("\n");
    }
}

QString AnanDiscovery::radioIdentity(const QString& baseSerial, const QHostAddress& address)
{
    if (address.isNull() || !identityIsSplit(baseSerial))
        return baseSerial;
    return baseSerial + QLatin1Char('@') + address.toString();
}

void AnanDiscovery::setDirectTargets(const QList<QHostAddress>& targets)
{
    m_directTargets = targets;
}

QString AnanDiscovery::macToSerial(const std::array<std::uint8_t, 6>& mac)
{
    QStringList parts;
    parts.reserve(6);
    for (const std::uint8_t b : mac)
        parts << QStringLiteral("%1").arg(b, 2, 16, QLatin1Char('0')).toUpper();
    return parts.join(QLatin1Char(':'));
}

QString AnanDiscovery::effectiveNickname(const QString& family, const QString& serial,
                                         const QString& fallback)
{
    auto& settings = AppSettings::instance();
    const QString custom = settings
                                .radioFeature(family, serial,
                                              QString::fromLatin1(kIdentityFeature))
                                .value(QLatin1String(kNicknameField))
                                .toString()
                                .trimmed();
    return custom.isEmpty() ? fallback : custom;
}

void AnanDiscovery::setNickname(const QString& family, const QString& serial,
                                const QString& name)
{
    auto& settings = AppSettings::instance();
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        settings.removeRadioFeature(family, serial, QString::fromLatin1(kIdentityFeature));
    } else {
        settings.setRadioFeature(
            family, serial, QString::fromLatin1(kIdentityFeature), 1,
            QJsonObject{{QLatin1String(kNicknameField), trimmed}});
    }
    settings.save();
}

bool AnanDiscovery::hasCustomNickname(const QString& family, const QString& serial)
{
    return !effectiveNickname(family, serial, QString()).isEmpty();
}

bool AnanDiscovery::nicknameLivesOnRadio(const RadioInfo& info)
{
    // RadioInfo::family defaults to "flex", and legacy/default-constructed
    // entries leave it empty — both mean Flex, the only family with an
    // on-radio name store.
    return info.family.isEmpty()
        || info.family.compare(QLatin1String("flex"), Qt::CaseInsensitive) == 0;
}

AnanDiscovery::AnanDiscovery(QObject* parent) : QObject(parent)
{
    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &AnanDiscovery::onSweepTimer);
}

AnanDiscovery::~AnanDiscovery() = default;

bool AnanDiscovery::isRunning() const noexcept
{
    return m_timer && m_timer->isActive();
}

void AnanDiscovery::start(int intervalMs)
{
    // The timer starts even if sweepNow()'s bind fails: every sweep retries
    // it, so discovery recovers without a restart.
    m_timer->start(intervalMs);
    sweepNow();   // don't make the operator wait a full interval for the first sweep
}

void AnanDiscovery::setSweepPaused(bool paused)
{
    if (!m_timer)
        return;
    if (paused) {
        m_timer->stop();
    } else if (!m_timer->isActive()) {
        m_timer->start();   // keeps the interval start() set
        sweepNow();
    }
}

void AnanDiscovery::stop()
{
    if (m_timer)
        m_timer->stop();
    if (m_socket) {
        m_socket->deleteLater();
        m_socket = nullptr;
    }
    m_seen.clear();
    m_log.reset();
}

bool AnanDiscovery::openSocket()
{
    auto* socket = new QUdpSocket(this);
    if (!socket->bind(QHostAddress::AnyIPv4, 0)) {
        m_log.bindFailed(socket->errorString());
        socket->deleteLater();
        return false;
    }
    m_log.bindSucceeded();
    enableBroadcast(*socket);
    connect(socket, &QUdpSocket::readyRead, this, &AnanDiscovery::onReadyRead);
    m_socket = socket;
    return true;
}

void AnanDiscovery::sweepNow()
{
    // start() starts the timer before its first sweep, and stop() stops it,
    // so this is also the stopped case.
    if (!isRunning()) {
        return;
    }
    // MicronSDR branch, build 921: the USB device first (no socket needed).
    probeMicronUsb();
    // One socket for the session: a wildcard bind does not depend on which
    // interfaces are up, so it is made once, when there is none.
    if (!m_socket && !openSocket()) {
        return;
    }
    const auto pkt = buildDiscovery();
    // Build 194: the same boards with Protocol 1 firmware answer only the
    // Protocol 1 request (EF FE 02), sent to the same targets.
    const auto pkt1 = hl2::discoveryRequest();
    // The kernel routes each directed broadcast from this wildcard socket.
    // This reaches a second NIC on a distinct subnet; two NICs on the same
    // subnet still follow the preferred route rather than each being swept.
    // Replies return to this socket and are de-duplicated by MAC in onReadyRead().
    const QList<QHostAddress> targets = broadcastTargets(liveAddressEntries());
    m_log.targetsListed(targets);
    for (const QHostAddress& target : targets) {
        if (m_socket->writeDatagram(reinterpret_cast<const char*>(pkt.data()),
                                    static_cast<qint64>(pkt.size()),
                                    target, kRadioPort) >= 0) {
            m_log.sendSucceeded(target);
        } else {
            m_log.sendFailed(target, m_socket->errorString());
        }
        m_socket->writeDatagram(reinterpret_cast<const char*>(pkt1.data()),
                                static_cast<qint64>(pkt1.size()), target, kRadioPort);
    }
    // Build 1079: the addresses the operator entered, asked directly.
    for (const QHostAddress& target : std::as_const(m_directTargets)) {
        m_socket->writeDatagram(reinterpret_cast<const char*>(pkt.data()),
                                static_cast<qint64>(pkt.size()), target, kRadioPort);
        m_socket->writeDatagram(reinterpret_cast<const char*>(pkt1.data()),
                                static_cast<qint64>(pkt1.size()), target, kRadioPort);
    }
}

void AnanDiscovery::onSweepTimer()
{
    // The previous sweep's reply window ends here.
    m_log.sweepClosed();

    // Age out anything that missed too many consecutive sweeps before
    // probing again, so a radio that is unplugged disappears from the picker.
    for (auto it = m_seen.begin(); it != m_seen.end();) {
        if (++it.value().missedSweeps > kMissedSweepsBeforeLost) {
            const QString serial = it.key();
            it = m_seen.erase(it);
            emit radioLost(serial);
        } else {
            ++it;
        }
    }
    sweepNow();
}

void AnanDiscovery::onReadyRead()
{
    while (m_socket && m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram dg = m_socket->receiveDatagram();
        const QByteArray data = dg.data();
        const std::span<const std::uint8_t> bytes{reinterpret_cast<const std::uint8_t*>(data.constData()),
                                                  static_cast<std::size_t>(data.size())};
        auto reply = parseDiscoveryReply(bytes);
        bool protocol1 = false;
        if (!reply) {
            // Protocol 1 firmware (build 194): the reply in the Protocol 1
            // layout, its board type mapped to the Protocol 2 id (so the
            // model, the serial and the settings are the same radio's).
            if (const auto r1 = hl2::parseDiscoveryReply(bytes)) {
                if (const auto id = p2BoardIdForP1(r1->boardId, r1->gatewareVersion)) {
                    DiscoveryReply r;
                    r.streaming = r1->streaming;
                    r.mac = r1->mac;
                    r.boardId = *id;
                    r.firmwareVer = r1->gatewareVersion;
                    reply = r;
                    protocol1 = true;
                }
            }
        }
        // ANAN-100D port: ANGELIA (100D), ORION (200D) and SATURN (G2).
        if (!reply || !reply->isSupportedAnan())
            continue;   // not an ANAN this build drives (or not a discovery reply)
        if (protocol1)
            noteProtocol1Host(dg.senderAddress().toIPv4Address(),
                              Protocol1HostInfo{reply->boardId,
                                                static_cast<std::uint8_t>(reply->firmwareVer),
                                                isRedPitayaMac(reply->mac)});   // build 906
        else
            noteProtocol1Host(dg.senderAddress().toIPv4Address(), false);
        m_log.replyListed();

        // Build 221: the adapter the reply came in on -- the session binds to
        // it when the wildcard socket gets nothing (AnanRoute.h).
        const LocalRoute route = localRouteFor(dg);
        if (route.valid()) {
            noteHostRoute(dg.senderAddress().toIPv4Address(), route.local.toIPv4Address());
            const QString key = dg.senderAddress().toString() + QLatin1Char('>') + route.local.toString();
            if (!m_routesLogged.contains(key)) {
                m_routesLogged.insert(key);
                const bool inSubnet = sameSubnet(route.local, dg.senderAddress(), route.prefix);
                if (inSubnet)
                    qCInfo(lcDiscovery).noquote().nospace()
                        << "ANAN discovery: " << dg.senderAddress().toString() << " answered on adapter \""
                        << route.adapter << "\" (" << route.local.toString() << "/" << route.prefix << ")";
                else
                    qCWarning(lcDiscovery).noquote().nospace()
                        << "ANAN discovery: " << dg.senderAddress().toString() << " answered on adapter \""
                        << route.adapter << "\" (" << route.local.toString() << "/" << route.prefix
                        << "), which is NOT the radio's subnet: direct packets to the radio may not reach it."
                           " Put the adapter and the radio in one subnet.";
            }
        }

        RadioInfo info;
        info.family   = QStringLiteral("anan");
        info.address  = dg.senderAddress();
        info.port     = kRadioPort;
        if (route.valid())
            info.sessionBindAddress = route.local;
        info.model    = modelName(reply->boardId);
        // Build 723: a Hermes-Lite 2 speaks only Protocol 1 -- no need to say it.
        info.name     = (protocol1 && reply->boardId != kBoardIdHermesLite)
                            ? info.model + QStringLiteral(" (Protocol 1)") : info.model;
        // Build 1079: a second radio of the same board type at another
        // address, both answering now -> they are told apart by address from
        // now on (radioIdentity). The plain entry is dropped; both come back
        // under their new names with their next replies.
        const QString baseSerial = stableSerial(reply->mac, reply->boardId);
        if (!identityIsSplit(baseSerial)) {
            const auto other = m_seen.find(baseSerial);
            if (other != m_seen.end() && other.value().missedSweeps == 0
                && other.value().info.address != dg.senderAddress()) {
                qCWarning(lcDiscovery).noquote()
                    << "ANAN discovery: two radios of one board type answer (" << baseSerial << "at"
                    << other.value().info.address.toString() << "and" << dg.senderAddress().toString()
                    << ") -- from now on each is known by its address";
                markIdentitySplit(baseSerial);
                m_seen.erase(other);
                emit radioLost(baseSerial);
            }
        }
        info.serial   = radioIdentity(baseSerial, dg.senderAddress());
        info.nickname = effectiveNickname(QStringLiteral("anan"), info.serial, info.model);
        info.version  = QString::number(reply->firmwareVer);
        // A bare integer is not self-describing in a status bar -- and this
        // one especially: it is a gateware bitstream number, not a software
        // version (discrepancy #1, see P2Protocol.h's DiscoveryReply).
        info.versionLabel = protocol1 ? QStringLiteral("Protocol 1 gateware") : QStringLiteral("Gateware");
        // A radio already streaming to another client answers with 0x03.
        // Show it as present-but-taken rather than hiding it.
        info.inUse    = reply->streaming;
        info.status   = reply->streaming ? QStringLiteral("In_Use")
                                         : QStringLiteral("Available");

        noteSeen(info);
    }
}

void AnanDiscovery::noteSeen(const RadioInfo& info)
{
    auto it = m_seen.find(info.serial);
    if (it == m_seen.end()) {
        m_seen.insert(info.serial, Seen{info, 0});
        emit radioDiscovered(info);
    } else {
        it.value().missedSweeps = 0;
        // Only re-emit when something the picker displays actually changed.
        const RadioInfo& prev = it.value().info;
        const bool changed = prev.address != info.address
                          || prev.status  != info.status
                          || prev.version != info.version;
        it.value().info = info;
        if (changed)
            emit radioUpdated(info);
    }
    emit radioSeen(info);
}

void AnanDiscovery::probeMicronUsb()
{
    for (const micron::MicronUsb::Present& p : micron::MicronUsb::probe()) {
        RadioInfo info;
        info.family = QStringLiteral("anan");
        // No network address: the loopback stands in, so the connect path's
        // address check passes; Hl2Backend knows the device by its serial.
        info.address = QHostAddress(QHostAddress::LocalHost);
        info.port = 0;
        info.model = QStringLiteral("Micron-TRX");
        info.name = QStringLiteral("Micron-TRX (USB)");
        info.serial = QStringLiteral("MICRON-") + (p.serial.isEmpty() ? QStringLiteral("0") : p.serial);
        info.nickname = effectiveNickname(QStringLiteral("anan"), info.serial, info.model);
        info.versionLabel = QStringLiteral("USB");
        // Open in another program (MicronSDR): present but taken.
        info.inUse = p.opened;
        info.status = p.opened ? QStringLiteral("In_Use") : QStringLiteral("Available");
        noteSeen(info);
    }
}

}  // namespace AetherSDR::anan
