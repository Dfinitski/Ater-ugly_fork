#include <QtGlobal>
#if defined(Q_OS_WIN) && defined(HAVE_HIDAPI)

#include "UlanziDialWindowsManager.h"
#include "HidDiscovery.h"
#include "core/LogManager.h"
#include "core/UlanziChordDecoder.h"
#include "core/UlanziDialIds.h"

#include <QDebug>
#include <QSet>
#include <QTimer>

#include <cstdlib>

#include <hidapi/hidapi.h>

namespace AetherSDR {

namespace {

// Map HID usage codes (consumer page 0x0C, keyboard page 0x07) into the
// Linux keycode integer space so we share the same signature output
// format with the Linux backend.
int hidConsumerToLinuxKey(unsigned short consumerUsage)
{
    switch (consumerUsage) {
        case 0xCD: return UlanziKey::PlayPause;
        case 0xE2: return UlanziKey::Mute;
        case 0xB5: return UlanziKey::NextSong;
        case 0xB6: return UlanziKey::PreviousSong;
        case 0xE9: return UlanziKey::VolumeUp;
        case 0xEA: return UlanziKey::VolumeDown;
        default:   return -1;
    }
}

int hidKbdToLinuxKey(unsigned char keycode)
{
    switch (keycode) {
        case 0x06: return UlanziKey::C;   // HID Keyboard page 0x06 = C
        case 0x19: return UlanziKey::V;   // 0x19 = V
        case 0x1C: return UlanziKey::Y;   // 0x1C = Y
        case 0x1D: return UlanziKey::Z;   // 0x1D = Z
        case 0xE0: return UlanziKey::LeftCtrl;
        case 0xE4: return UlanziKey::RightCtrl;
        default:   return -1;
    }
}

constexpr const wchar_t* kProductMatch = L"Ulanzi Dial";

// ANAN fork build 1185 (operator, 28.12: a Ulanzi D100H over Bluetooth --
// Windows lists it as ..._Dev_VID&02fff1_PID&0082..., the dial's VID/PID --
// is not seen by the program). Only a product name with "Ulanzi Dial" was
// taken (#3485: other devices at this VID/PID); the D100H may name itself
// otherwise over Bluetooth. Taken now, any case: "Ulanzi", "Dial", "D100",
// "D200" -- or no name at all at this VID/PID (a BLE device whose strings
// Windows does not give). What is set aside, or cannot be opened, is logged
// once per name / path at the normal level (the debug line was not seen).
bool ulanziNameMatches(const wchar_t* product)
{
    if (!product || !*product)
        return true;
    const QString n = QString::fromWCharArray(product);
    if (n.contains(QString::fromWCharArray(kProductMatch), Qt::CaseInsensitive))
        return true;
    for (const char* k : {"ulanzi", "dial", "d100", "d200"})
        if (n.contains(QLatin1String(k), Qt::CaseInsensitive))
            return true;
    return false;
}

bool ulanziLogOnce(const QString& what)
{
    static QSet<QString> seen;
    if (seen.contains(what))
        return false;
    seen.insert(what);
    return true;
}

} // namespace

UlanziDialWindowsManager::UlanziDialWindowsManager(QObject* parent)
    : QObject(parent)
{
    HidDiscovery::init();
    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(POLL_INTERVAL_MS);
    connect(m_pollTimer, &QTimer::timeout, this, &UlanziDialWindowsManager::poll);

    m_hotplugTimer = new QTimer(this);
    m_hotplugTimer->setInterval(HOTPLUG_INTERVAL_MS);
    connect(m_hotplugTimer, &QTimer::timeout,
            this, &UlanziDialWindowsManager::hotplugCheck);
}

UlanziDialWindowsManager::~UlanziDialWindowsManager()
{
    stop();
}

void UlanziDialWindowsManager::start()
{
    // Idempotent like the Linux and macOS backends: MainWindow re-applies the
    // enable setting on every serial-settings change, and rescan() closes the
    // open dial first, which would drop and reattach it each time.
    if (!m_devices.isEmpty()) {
        m_hotplugTimer->start();
        return;
    }
    if (rescan()) {
        m_pollTimer->start();
        emit connectionChanged(true, m_deviceName);
    }
    m_hotplugTimer->start();
}

void UlanziDialWindowsManager::reportState()
{
    emit stateReported(!m_devices.isEmpty(), m_deviceName);
}

void UlanziDialWindowsManager::stop()
{
    m_pollTimer->stop();
    m_hotplugTimer->stop();
    closeAll();
}

bool UlanziDialWindowsManager::rescan()
{
    closeAll();
    // Filtered by VID/PID so hidapi reads only the cached attributes of other
    // HID devices. An unfiltered scan asks every device on the machine for its
    // strings and descriptor on each hotplug tick, on the thread that also
    // polls the RC-28 (#6225, #6204).
    struct hid_device_info* infos =
        HidDiscovery::enumerate(static_cast<unsigned short>(kUlanziVendorId),
                      static_cast<unsigned short>(kUlanziProductId));
    int seenAtIds = 0;   // build 1185
    for (auto* info = infos; info; info = info->next) {
        ++seenAtIds;
        const QString name = info->product_string ? QString::fromWCharArray(info->product_string) : QString();
        const QString where = QStringLiteral("usage page 0x%1 usage 0x%2 interface %3")
                                  .arg(info->usage_page, 4, 16, QLatin1Char('0'))
                                  .arg(info->usage, 4, 16, QLatin1Char('0'))
                                  .arg(info->interface_number);
        if (!ulanziNameMatches(info->product_string)) {
            if (ulanziLogOnce(QStringLiteral("name:") + name))
                qCInfo(lcDevices).noquote() << "UlanziDialWindowsManager: ignoring" << name
                                            << "at the dial's VID/PID (#3485;" << where << ")";
            continue;
        }
        hid_device* h = HidDiscovery::openPath(info->path);
        if (!h) {
            // Windows keeps a keyboard / mouse collection to itself; the
            // dial's other collections (consumer control) are read.
            if (ulanziLogOnce(QStringLiteral("open:") + QString::fromUtf8(info->path)))
                qCInfo(lcDevices).noquote() << "UlanziDialWindowsManager:" << (name.isEmpty() ? QStringLiteral("(no name)") : name)
                                            << where << "-- not opened (Windows keeps it)";
            continue;
        }
        if (ulanziLogOnce(QStringLiteral("opened:") + QString::fromUtf8(info->path)))
            qCInfo(lcDevices).noquote() << "UlanziDialWindowsManager: opened"
                                        << (name.isEmpty() ? QStringLiteral("(no name)") : name) << where;
        hid_set_nonblocking(h, 1);
        OpenDevice dev;
        dev.handle = h;
        dev.path = QString::fromUtf8(info->path);
        dev.productString = name.isEmpty() ? QStringLiteral("Ulanzi Dial") : name;
        dev.lastReport.resize(0);
        dev.usagePage = info->usage_page;   // build 1207
        dev.usage = info->usage;
        m_devices.append(dev);
    }
    hid_free_enumeration(infos);
    if (seenAtIds == 0 && ulanziLogOnce(QStringLiteral("none")))
        qCInfo(lcDevices) << "UlanziDialWindowsManager: no HID interface at VID 0xFFF1 PID 0x0082"
                             " (is the dial paired and connected?)";
    if (m_devices.isEmpty()) { m_deviceName.clear(); return false; }
    m_deviceName = m_devices.first().productString;
    qCInfo(lcDevices) << "UlanziDialWindowsManager: attached" << m_deviceName
                      << "(" << m_devices.size() << "HID interface(s))";
    return true;
}

void UlanziDialWindowsManager::closeAll()
{
    for (auto& d : m_devices) {
        if (d.handle) {
            hid_close(static_cast<hid_device*>(d.handle));
            d.handle = nullptr;
        }
    }
    m_devices.clear();
    if (!m_deviceName.isEmpty()) {
        const QString name = m_deviceName;
        m_deviceName.clear();
        qCInfo(lcDevices) << "UlanziDialWindowsManager: detached" << name;
        emit connectionChanged(false, name);
    }
    m_decoder.reset();
}

void UlanziDialWindowsManager::hotplugCheck()
{
    if (!m_devices.isEmpty()) return;
    if (rescan()) {
        m_pollTimer->start();
        emit connectionChanged(true, m_deviceName);
    }
}

void UlanziDialWindowsManager::poll()
{
    unsigned char buf[64];
    bool anyAlive = false;
    for (auto it = m_devices.begin(); it != m_devices.end(); ) {
        if (!it->handle) { it = m_devices.erase(it); continue; }
        int n = hid_read(static_cast<hid_device*>(it->handle), buf, sizeof(buf));
        if (n < 0) {
            qCDebug(lcDevices) << "UlanziDialWindowsManager: read failed on" << it->path;
            hid_close(static_cast<hid_device*>(it->handle));
            it->handle = nullptr;
            it = m_devices.erase(it);
            continue;
        }
        if (n > 0) handleReport(*it, buf, n);
        anyAlive = true;
        ++it;
    }
    if (!anyAlive) {
        const QString name = m_deviceName;
        m_deviceName.clear();
        m_pollTimer->stop();
        qCInfo(lcDevices) << "UlanziDialWindowsManager: detached" << name;
        emit connectionChanged(false, name);
    }
}

void UlanziDialWindowsManager::handleReport(OpenDevice& dev,
                                            const unsigned char* data, int len)
{
    // ANAN fork build 1207 (operator, 29.12, a user: "the dial connects now,
    // but it does not tune" -- a "Dial_Lite" over Bluetooth, five HID
    // collections, interface -1). Over Bluetooth LE every collection of the
    // dial shares one report map, so each report starts with its REPORT ID
    // (hidapi on Windows strips only a zero ID): a consumer report is
    // [id][usage_lo][usage_hi], a keyboard one [id][mod][res][k1..k6]. The
    // length heuristic took the id for the usage (0xE903 for Volume Up) and
    // nothing tuned. Now each handle is parsed as the collection it reads
    // (usage page / usage from the enumeration), with or without the id;
    // reports of other collections are not taken for keys. The first
    // reports of every collection are logged, so a dial that still does not
    // answer shows what it sends.
    if (dev.reportsLogged < 6) {
        ++dev.reportsLogged;
        QString hex;
        for (int i = 0; i < len && i < 16; ++i)
            hex += QStringLiteral("%1 ").arg(static_cast<int>(data[i]), 2, 16, QLatin1Char('0'));
        qCInfo(lcDevices).noquote()
            << QStringLiteral("UlanziDialWindowsManager: report from usage page 0x%1 usage 0x%2, %3 byte(s): %4")
                   .arg(static_cast<int>(dev.usagePage), 4, 16, QLatin1Char('0'))
                   .arg(static_cast<int>(dev.usage), 4, 16, QLatin1Char('0'))
                   .arg(len)
                   .arg(hex.trimmed());
    }

    if (dev.usagePage == 0x0001 && dev.usage == 0x0006) {
        // Keyboard: 8 bytes, or 9 with a report id in front.
        if (len == 9)
            handleKeyboardReport(dev, data + 1, 8);
        else if (len == 8)
            handleKeyboardReport(dev, data, 8);
        return;
    }

    if (dev.usagePage == 0x0001 && dev.usage == 0x0002) {
        // Mouse: some dials turn as a wheel. [id] buttons, x, y, wheel --
        // taken only when x and y stand still, as from a dial.
        int off = -1;
        if (len == 5)
            off = 1;
        else if (len == 4)
            off = 0;
        if (off >= 0 && data[off + 1] == 0 && data[off + 2] == 0 && data[off + 3] != 0) {
            const int wheel = static_cast<signed char>(data[off + 3]);
            for (int i = 0; i < std::abs(wheel); ++i)
                emitKeyTransition(wheel > 0 ? UlanziKey::VolumeUp : UlanziKey::VolumeDown, 1);
        }
        return;
    }

    if (dev.usagePage == 0x000C || dev.usagePage == 0) {
        // Consumer control: [id] usage_lo usage_hi. Tried with the id first
        // (Bluetooth), then without (USB); a zero usage is the release.
        // usagePage 0: an enumeration that gave none -- the old parsing.
        auto usageAt = [data, len](int off) -> int {
            if (off + 1 >= len)
                return -1;
            return static_cast<int>(data[off]) | (static_cast<int>(data[off + 1]) << 8);
        };
        int linuxKey = -1;
        const int withId = usageAt(1);
        if (len >= 3 && withId >= 0)
            linuxKey = hidConsumerToLinuxKey(static_cast<unsigned short>(withId));
        if (linuxKey < 0) {
            const int plain = usageAt(0);
            if (plain >= 0)
                linuxKey = hidConsumerToLinuxKey(static_cast<unsigned short>(plain));
        }
        if (linuxKey < 0 && dev.usagePage == 0 && len == 8) {
            handleKeyboardReport(dev, data, 8);   // the old length heuristic
            return;
        }
        if (linuxKey < 0)
            return;
        // Synthesise press + release (consumer-control reports usually
        // appear once per dial detent; nonzero means pressed).
        emitKeyTransition(linuxKey, 1);
        emitKeyTransition(linuxKey, 0);
        return;
    }
    // Vendor collections (0xFFF1, 0xFFFD, ...): not keys.
}

void UlanziDialWindowsManager::handleKeyboardReport(OpenDevice& dev,
                                                    const unsigned char* data, int len)
{
    // Standard keyboard report:
    //   [modifier_mask] [reserved] [key1] [key2] ... [key6]
    QVector<unsigned char> cur(data, data + len);
    QVector<unsigned char> prev = dev.lastReport;
    dev.lastReport = cur;

    const unsigned char mod = data[0];
    const unsigned char prevMod = prev.size() == 8 ? prev[0] : 0;
    // Ctrl transitions.
    const bool nowCtrl  = (mod      & 0x01) || (mod      & 0x10);
    const bool prevCtrl = (prevMod & 0x01) || (prevMod & 0x10);
    if (nowCtrl != prevCtrl)
        emitKeyTransition(UlanziKey::LeftCtrl, nowCtrl ? 1 : 0);
    // Pressed-keys diff: keys 2..7.
    auto contains = [](const QVector<unsigned char>& r, unsigned char k) -> bool {
        for (int i = 2; i < r.size() && i < 8; ++i)
            if (r[i] == k && k != 0) return true;
        return false;
    };
    for (int i = 2; i < len && i < 8; ++i) {
        const unsigned char k = data[i];
        if (k == 0 || contains(prev, k)) continue;
        const int linuxKey = hidKbdToLinuxKey(k);
        if (linuxKey >= 0) emitKeyTransition(linuxKey, 1);
    }
    for (int i = 2; i < prev.size() && i < 8; ++i) {
        const unsigned char k = prev[i];
        if (k == 0 || contains(cur, k)) continue;
        const int linuxKey = hidKbdToLinuxKey(k);
        if (linuxKey >= 0) emitKeyTransition(linuxKey, 0);
    }
}

void UlanziDialWindowsManager::emitKeyTransition(int linuxKey, int value)
{
    for (const auto& out : m_decoder.feed(linuxKey, value)) {
        if (out.kind == UlanziChordDecoder::Event::Kind::Tune)
            emit tuneSteps(out.tuneSteps);
        else
            emit buttonEvent(out.signature, out.action);
    }
}

} // namespace AetherSDR

#endif // Q_OS_WIN && HAVE_HIDAPI
