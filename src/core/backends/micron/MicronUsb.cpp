// MicronSDR branch, element 1: the Micron-TRX USB transport. See MicronUsb.h.
// A port of MicronSDR's MicronTrx (receiver part); the constants, the order of
// the calls and the thread layout are MicronSDR's.

#include "MicronUsb.h"

#include "core/LogManager.h"

#include <QMutexLocker>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace AetherSDR::micron {

namespace {

// FTDI D2XX constants
constexpr quint32 FT_OK = 0;
constexpr quint32 FT_OPEN_BY_DESCRIPTION = 2;
constexpr quint32 FT_PURGE_RX = 1;
constexpr quint32 FT_PURGE_TX = 2;
constexpr unsigned char FT_BITMODE_RESET = 0x00;
constexpr unsigned char FT_BITMODE_SYNCFF = 0x40;

// Device and protocol
const char kDeviceDescription[] = "SDR-Micron";
const unsigned char kPreamble[8] = { 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0xD5 };
constexpr int kRxSamplesPerPacket = 82;            // 24-bit IQ pairs in RX0 / RX1
constexpr float kRxScale = 1.0f / 8388608.0f;      // 24-bit full scale (2^23) -> 1.0 = 0 dBFS
constexpr qint64 kLinkTimeoutMs = 3000;            // no data this long: the connection is lost
constexpr quint32 kReadChunk = 1024;               // bytes per FT_Read (~2.2 ms of the stream)

// Adaptive resampler (MicronSDR's values)
constexpr int kRsTaps = 64;                        // interpolation filter length
constexpr int kRsPhases = 256;                     // fractional positions (linear between them)
constexpr double kRsBeta = 10.0;                   // Kaiser; error < -90 dB up to +-0.45 Fs
constexpr double kRsFs = 48000.0;
constexpr double kRsPi = 3.14159265358979323846;
constexpr double kRsLpTau = 1.0;                   // s, each of two low passes on the fill error
constexpr double kRsKp = 0.5e-6;                   // ratio per sample of fill error (~40 s)
constexpr double kRsTi = 120.0;                    // s, integral time; damping ~0.85
constexpr int kRsBurstMax = 4096;                  // limit of the "virtual" samples since the last data
constexpr double kRsAcqTime = 15.0;                // s, the clock mismatch measurement after the start
constexpr double kRsMaxDev = 2000e-6;              // +-2000 ppm
constexpr int kRsDrop = 16384;                     // fill above target + this: the excess dropped
constexpr int kRsHist = kRsTaps / 2 - 1;           // samples needed before the current one
constexpr int kRsLbSize = 65536;                   // local buffer, samples

// Band scope (BS0)
constexpr int kBs0DefaultRate = 3;                 // 384 kHz until the panorama asks for another
constexpr int kBs0Packets = 13;                    // PN 0..12
constexpr int kBs0Bytes = 6144;                    // 2048 words x 3 bytes
constexpr int kBs0Payload = 492;                   // data bytes per packet (the last one: 240)
// Header byte 13 = 1: a 2048-bin frame (48 kHz with a period under 100 ms):
// 7 packets PN 0..6, 3072 bytes, the last packet 120 bytes.
constexpr int kBs0PacketsHalf = 7;
constexpr int kBs0BytesHalf = 3072;
constexpr std::size_t kBs0QueueMax = 16;           // frames kept for the reader (0.4 s at 25 ms)
constexpr bool kBs0Mirror = false;                 // true: reverse the bins (MicronSDR: false)

// UCP byte offsets
enum {
    UCP_RX0_FREQ = 18,      // 18..21, Hz, big-endian
    UCP_RX1_FREQ = 22,
    UCP_BS0_FREQ = 26,      // 26..29, band scope centre
    UCP_TX0_FREQ = 30,
    UCP_ATT = 34,
    UCP_BS0_RATE = 35,
    UCP_LNA = 36,
    UCP_BPF_BYPASS = 38,
    UCP_RX0_RATE = 39,      // 0 = 48 kHz
    UCP_RX1_RATE = 40,
    UCP_BS0_PERIOD = 41,    // 0 = 100 ms, 1 = 50 ms, 2 = 25 ms
    UCP_FW_PREFIX = 11,     // 11..14, "XXX-"
    UCP_FW_VERSION = 61     // 61..63
};

// The size of a packet by its 3-character command, 0 = unknown.
int packetSize(const unsigned char* cmd)
{
    if (!std::memcmp(cmd, "RX0", 3) || !std::memcmp(cmd, "RX1", 3) || !std::memcmp(cmd, "BS0", 3)
        || !std::memcmp(cmd, "TX0", 3))
        return 508;
    if (!std::memcmp(cmd, "UCP", 3))
        return 64;
    if (!std::memcmp(cmd, "CDC", 3) || !std::memcmp(cmd, "CDA", 3))
        return 262;
    if (!std::memcmp(cmd, "SCP", 3))
        return 16;
    if (!std::memcmp(cmd, "CDR", 3) || !std::memcmp(cmd, "PIC", 3))
        return 32;
    return 0;
}

qint64 nowUs()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Modified Bessel function of the first kind, order 0 (Kaiser window).
double besselI0(double x)
{
    double sum = 1.0, term = 1.0;
    const double q = x * x / 4.0;
    for (int k = 1; k < 50; ++k) {
        term *= q / (static_cast<double>(k) * k);
        sum += term;
        if (term < sum * 1e-17)
            break;
    }
    return sum;
}

void putBe32(unsigned char* p, quint32 v)
{
    p[0] = static_cast<unsigned char>((v >> 24) & 0xFF);
    p[1] = static_cast<unsigned char>((v >> 16) & 0xFF);
    p[2] = static_cast<unsigned char>((v >> 8) & 0xFF);
    p[3] = static_cast<unsigned char>(v & 0xFF);
}

} // namespace

MicronUsb::MicronUsb(QObject* parent)
    : QThread(parent)
{
    std::memset(m_ctrl, 0, sizeof(m_ctrl));

    // Polyphase windowed-sinc table: phase p gives the fractional delay
    // mu = p / PHASES, tap k is applied to sample (current + k - HIST).
    m_firTab.resize(static_cast<std::size_t>((kRsPhases + 1) * kRsTaps));
    m_firDiff.resize(static_cast<std::size_t>(kRsPhases * kRsTaps));
    for (int p = 0; p <= kRsPhases; ++p) {
        const double mu = static_cast<double>(p) / kRsPhases;
        double sum = 0.0;
        for (int k = 0; k < kRsTaps; ++k) {
            const double x = (k - kRsHist) - mu;   // distance from the wanted point
            const double sinc = (std::fabs(x) < 1e-12) ? 1.0 : std::sin(kRsPi * x) / (kRsPi * x);
            const double t = (x + kRsTaps / 2.0) / kRsTaps * 2.0 - 1.0;   // -1..1 over the window
            const double a = 1.0 - t * t;
            const double w = (a > 0) ? besselI0(kRsBeta * std::sqrt(a)) / besselI0(kRsBeta) : 0.0;
            m_firTab[static_cast<std::size_t>(p * kRsTaps + k)] = static_cast<float>(sinc * w);
            sum += sinc * w;
        }
        for (int k = 0; k < kRsTaps; ++k) {   // unity gain at DC
            float& v = m_firTab[static_cast<std::size_t>(p * kRsTaps + k)];
            v = static_cast<float>(v / sum);
        }
    }
    for (int p = 0; p < kRsPhases; ++p)
        for (int k = 0; k < kRsTaps; ++k)
            m_firDiff[static_cast<std::size_t>(p * kRsTaps + k)] =
                m_firTab[static_cast<std::size_t>((p + 1) * kRsTaps + k)]
                - m_firTab[static_cast<std::size_t>(p * kRsTaps + k)];

    m_bs0Raw.assign(kBs0Bytes, 0);
    m_bs0Last.db.assign(BS0_BINS, -160.0f);
    for (int r = 0; r < BS0_RATES; ++r)
        m_bs0Cache[r] = m_bs0Last;
    m_bs0Rate = kBs0DefaultRate;

    m_lbI.assign(kRsLbSize, 0.0f);
    m_lbQ.assign(kRsLbSize, 0.0f);
    resetResampler();
}

MicronUsb::~MicronUsb()
{
    close();
}

// ---------------------------------------------------------------------------
// FTDI library
// ---------------------------------------------------------------------------

bool MicronUsb::loadD2xx(QString* err)
{
    if (m_ftLib.isLoaded())
        return true;

    m_ftLib.setFileName(QStringLiteral("ftd2xx"));   // ftd2xx.dll on Windows, libftd2xx.so on Linux
    if (!m_ftLib.load()) {
        *err = QStringLiteral("FTDI D2XX driver not found (ftd2xx): ") + m_ftLib.errorString();
        return false;
    }

    m_ftOpenEx = reinterpret_cast<tOpenEx>(m_ftLib.resolve("FT_OpenEx"));
    m_ftClose = reinterpret_cast<tClose>(m_ftLib.resolve("FT_Close"));
    m_ftRead = reinterpret_cast<tRead>(m_ftLib.resolve("FT_Read"));
    m_ftWrite = reinterpret_cast<tWrite>(m_ftLib.resolve("FT_Write"));
    m_ftSetBitMode = reinterpret_cast<tSetBitMode>(m_ftLib.resolve("FT_SetBitMode"));
    m_ftSetTimeouts = reinterpret_cast<tSetTimeouts>(m_ftLib.resolve("FT_SetTimeouts"));
    m_ftSetLatencyTimer = reinterpret_cast<tSetLatencyTimer>(m_ftLib.resolve("FT_SetLatencyTimer"));
    m_ftSetUSBParameters = reinterpret_cast<tSetUSBParameters>(m_ftLib.resolve("FT_SetUSBParameters"));
    m_ftGetQueueStatus = reinterpret_cast<tGetQueueStatus>(m_ftLib.resolve("FT_GetQueueStatus"));
    m_ftPurge = reinterpret_cast<tPurge>(m_ftLib.resolve("FT_Purge"));
    m_ftGetDeviceInfo = reinterpret_cast<tGetDeviceInfo>(m_ftLib.resolve("FT_GetDeviceInfo"));

    if (!m_ftOpenEx || !m_ftClose || !m_ftRead || !m_ftWrite || !m_ftSetBitMode || !m_ftSetTimeouts
        || !m_ftSetLatencyTimer || !m_ftSetUSBParameters || !m_ftGetQueueStatus || !m_ftPurge
        || !m_ftGetDeviceInfo) {
        *err = QStringLiteral("FTDI D2XX library is incomplete or has a wrong version");
        m_ftLib.unload();
        return false;
    }
    return true;
}

bool MicronUsb::usbWrite(const unsigned char* data, int len)
{
    QMutexLocker lock(&m_ftMutex);
    if (!m_hDev)
        return false;
    quint32 written = 0;
    const FT_STATUS st = m_ftWrite(m_hDev, const_cast<unsigned char*>(data),
                                   static_cast<quint32>(len), &written);
    if (st != FT_OK || written != static_cast<quint32>(len)) {
        qCWarning(lcHl2) << "MicronUsb: FT_Write failed, status" << st << "written" << written
                         << "of" << len;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Open / close
// ---------------------------------------------------------------------------

// Open the FTDI chip and set it up (synchronous FIFO), as at the first start.
bool MicronUsb::initDevice(FT_HANDLE* ph, QString* info)
{
    FT_HANDLE h = nullptr;
    *ph = nullptr;
    if (m_ftOpenEx(const_cast<char*>(kDeviceDescription), FT_OPEN_BY_DESCRIPTION, &h) != FT_OK
        || h == nullptr) {
        *info = QStringLiteral("Micron-TRX (SDR-Micron) not found");
        return false;
    }

    // MicronSDR's sequence (the Python example of the device)
    m_ftSetBitMode(h, 0xFF, FT_BITMODE_RESET);
    QThread::msleep(100);
    if (m_ftSetBitMode(h, 0xFF, FT_BITMODE_SYNCFF) != FT_OK) {
        m_ftClose(h);
        *info = QStringLiteral("Micron-TRX: can't set synchronous FIFO mode");
        return false;
    }
    m_ftSetTimeouts(h, 100, 100);           // read, write, ms
    m_ftSetLatencyTimer(h, 2);
    m_ftSetUSBParameters(h, 1024, 1024);    // USB transfer sizes, bytes: small, so the data come
                                            // every ~2 ms and the output goes out evenly
    QThread::msleep(1500);                  // device initialisation
    m_ftPurge(h, FT_PURGE_RX | FT_PURGE_TX);

    quint32 type = 0, id = 0;
    char serial[16] = { 0 };
    char descr[64] = { 0 };
    m_ftGetDeviceInfo(h, &type, &id, serial, descr, nullptr);
    {
        QMutexLocker lock(&m_ctrlMutex);
        m_devInfo = QStringLiteral("%1   S/N %2")
                        .arg(QString::fromLatin1(descr), QString::fromLatin1(serial));
    }
    *ph = h;
    return true;
}

QString MicronUsb::deviceText() const
{
    QMutexLocker lock(&m_ctrlMutex);
    if (m_fw.isEmpty())
        return m_devInfo;
    return QString(m_devInfo + QStringLiteral("   F/W ") + m_fw);
}

QList<MicronUsb::Present> MicronUsb::probe()
{
    // FT_CreateDeviceInfoList / FT_GetDeviceInfoDetail: the device list of
    // the driver, no handle opened (an open device is listed with flag bit 0).
    typedef FT_STATUS (MICRON_FTCALL* tCreateList)(quint32*);
    typedef FT_STATUS (MICRON_FTCALL* tGetDetail)(quint32, quint32*, quint32*, quint32*, quint32*,
                                                  char*, char*, FT_HANDLE*);
    static QMutex mutex;
    static QLibrary lib;
    static bool tried = false;
    static tCreateList createList = nullptr;
    static tGetDetail getDetail = nullptr;
    QMutexLocker lock(&mutex);
    if (!tried) {
        tried = true;
        lib.setFileName(QStringLiteral("ftd2xx"));
        if (lib.load()) {
            createList = reinterpret_cast<tCreateList>(lib.resolve("FT_CreateDeviceInfoList"));
            getDetail = reinterpret_cast<tGetDetail>(lib.resolve("FT_GetDeviceInfoDetail"));
        }
        if (!createList || !getDetail)
            qCInfo(lcHl2) << "MicronUsb: FTDI D2XX driver (ftd2xx) not available -"
                          << "Micron-TRX is not looked for";
    }
    QList<Present> out;
    if (!createList || !getDetail)
        return out;
    quint32 n = 0;
    if (createList(&n) != FT_OK)
        return out;
    for (quint32 i = 0; i < n && i < 32; ++i) {
        quint32 flags = 0, type = 0, id = 0, loc = 0;
        char serial[16] = { 0 };
        char descr[64] = { 0 };
        FT_HANDLE h = nullptr;
        if (getDetail(i, &flags, &type, &id, &loc, serial, descr, &h) != FT_OK)
            continue;
        serial[sizeof(serial) - 1] = 0;
        descr[sizeof(descr) - 1] = 0;
        if (std::strcmp(descr, kDeviceDescription) != 0)
            continue;
        Present p;
        p.serial = QString::fromLatin1(serial);
        p.opened = (flags & 1u) != 0;
        out.append(p);
    }
    return out;
}

bool MicronUsb::open(QString* info)
{
    if (m_hDev) {
        // Resume after pause(): the consumer is not reading now, so the ring
        // can be emptied from this thread.
        m_rx0Ring.skip(m_rx0Ring.available());
        resetResampler();
        m_seqReset = true;
        m_rx0Notified = false;
        m_streaming = true;
        sendScp(true);
        sendUcp();
        *info = deviceText();
        qCInfo(lcHl2) << "MicronUsb: resumed";
        return true;
    }

    QString err;
    if (!loadD2xx(&err)) {
        *info = err;
        qCWarning(lcHl2) << "MicronUsb:" << err;
        return false;
    }

    // The reader thread may still be running: stop it, open here.
    if (isRunning()) {
        m_running = false;
        wait(5000);
    }

    FT_HANDLE h = nullptr;
    if (!initDevice(&h, info)) {
        qCWarning(lcHl2) << "MicronUsb:" << *info;
        return false;
    }

    // Reset the state. The reader and the consumer are not running now.
    m_inBuf.clear();
    m_inBuf.reserve(4 * kReadChunk);
    {
        QMutexLocker lock(&m_ctrlMutex);
        m_gotDefaults = false;
    }
    m_rx0Ring.reset();
    m_adcClip = false;
    resetResampler();             // keeps the clock mismatch estimate of the previous run
    m_lastSeq = -1;
    m_stRx0Packets = 0;
    m_stSeqLost = 0;
    m_stLostSync = 0;
    m_stRingFull = 0;
    m_stUnderruns = 0;
    m_stDropped = 0;
    m_stClip = 0;
    m_rx0Notified = false;
    m_rx0PacketsTotal = 0;
    m_rxBytesTotal = 0;
    m_seqLostTotal = 0;
    // Build 938: RX1 off, the USB sizes as initDevice set them (MicronSDR's).
    {
        QMutexLocker lock(&m_ctrlMutex);
        m_rx1On = false;
    }
    m_echoRx1Freq = -1;
    m_echoRx1Rate = -1;
    m_rx1LastSeq = -1;
    m_rx1SeqLostTotal = 0;
    m_usbXferReq = 0;
    m_readChunk = static_cast<int>(kReadChunk);
    disarmRx1Capture();
    {
        QMutexLocker lock(&m_ftMutex);
        m_hDev = h;
    }
    m_running = true;
    start(QThread::TimeCriticalPriority);

    // Enable RX0. The device answers with RX0 packets, each followed by a
    // UCP; the first UCP gives the device's defaults, then our settings go
    // out (onUcp).
    m_streaming = true;
    sendScp(true);

    *info = deviceText();
    qCInfo(lcHl2).noquote() << "MicronUsb: opened" << *info;
    return true;
}

void MicronUsb::pause()
{
    m_streaming = false;          // no data expected: the watchdog waits
    if (!m_hDev)
        return;
    sendScp(false);
    qCInfo(lcHl2) << "MicronUsb: paused";
}

void MicronUsb::close()
{
    m_streaming = false;
    if (m_hDev)
        sendScp(false);           // every stream off
    m_running = false;
    wait(5000);                   // the reader ends after one read timeout
    if (!m_hDev)
        return;

    QMutexLocker lock(&m_ftMutex);
    m_ftSetBitMode(m_hDev, 0xFF, FT_BITMODE_RESET);
    QThread::msleep(100);
    m_ftClose(m_hDev);
    m_hDev = nullptr;
    qCInfo(lcHl2) << "MicronUsb: closed";
}

// ---------------------------------------------------------------------------
// Control packets
// ---------------------------------------------------------------------------

void MicronUsb::sendScp(bool rx0)
{
    unsigned char pkt[16];
    std::memset(pkt, 0, sizeof(pkt));
    std::memcpy(pkt, kPreamble, 8);
    std::memcpy(pkt + 8, "SCP", 3);
    pkt[11] = rx0 ? 1 : 0;        // RX0 enable
    {
        QMutexLocker lock(&m_ctrlMutex);
        pkt[12] = (rx0 && m_rx1On) ? 1 : 0;   // build 938: RX1 for the WB window
    }
    pkt[13] = rx0 ? 1 : 0;        // BS0 enable (the band scope for the panorama)
    pkt[14] = 0;                  // TX0: a later element
    pkt[15] = 0;                  // CDC (the codec): a later element
    qCInfo(lcHl2) << "MicronUsb: SCP RX0" << pkt[11] << "RX1" << pkt[12] << "BS0" << pkt[13]
                  << "TX0" << pkt[14] << "CDC" << pkt[15];
    usbWrite(pkt, sizeof(pkt));
}

void MicronUsb::sendUcp()
{
    unsigned char pkt[64];
    {
        QMutexLocker lock(&m_ctrlMutex);
        if (!m_gotDefaults)
            return;               // sent when the first UCP of the device arrives
        putBe32(m_ctrl + UCP_RX0_FREQ, static_cast<quint32>(m_rx0Freq));
        m_ctrl[UCP_RX0_RATE] = 0;   // 48 kHz
        putBe32(m_ctrl + UCP_BS0_FREQ, static_cast<quint32>(m_bs0Freq));
        m_ctrl[UCP_BS0_RATE] = static_cast<unsigned char>(m_bs0Rate);
        m_ctrl[UCP_BS0_PERIOD] = static_cast<unsigned char>(m_bs0Period);
        if (m_rx1On) {   // build 938: RX1 for the WB window
            putBe32(m_ctrl + UCP_RX1_FREQ, static_cast<quint32>(m_rx1Freq));
            m_ctrl[UCP_RX1_RATE] = static_cast<unsigned char>(m_rx1Rate);
        }
        if (m_attSet) {
            m_ctrl[UCP_ATT] = static_cast<unsigned char>(std::clamp(m_attDb, 0, 31));
            m_ctrl[UCP_LNA] = m_lnaOn ? 1 : 0;
        }
        if (m_bpfBypassSet)   // build 934
            m_ctrl[UCP_BPF_BYPASS] = m_bpfBypass ? 1 : 0;
        std::memcpy(pkt, m_ctrl, sizeof(pkt));
    }
    usbWrite(pkt, sizeof(pkt));
}

// Negative frequencies: a real ADC signal has the mirror image at -f, so the
// device is tuned to |f| and the result mirrored: RX0 with Q negated
// (conjugate), BS0 with the bins reversed.
void MicronUsb::setFrequencies(qint64 rx0Hz, qint64 bs0Hz)
{
    if (std::llabs(rx0Hz) > 0xFFFFFFFFLL || std::llabs(bs0Hz) > 0xFFFFFFFFLL)
        return;
    {
        QMutexLocker lock(&m_ctrlMutex);
        m_rx0Freq = std::llabs(rx0Hz);
        m_rx0Mirror = rx0Hz < 0;
        m_bs0Freq = std::llabs(bs0Hz);
        m_bs0MirrorReq = bs0Hz < 0;
    }
    if (m_hDev)
        sendUcp();
}

void MicronUsb::setRx0Freq(qint64 hz)
{
    if (std::llabs(hz) > 0xFFFFFFFFLL)
        return;
    {
        QMutexLocker lock(&m_ctrlMutex);
        m_rx0Freq = std::llabs(hz);
        m_rx0Mirror = hz < 0;
    }
    if (m_hDev)
        sendUcp();
}

void MicronUsb::setAttLna(int attDb, bool lna)
{
    {
        QMutexLocker lock(&m_ctrlMutex);
        const int a = std::clamp(attDb, 0, 31);
        if (m_attSet && m_attDb == a && m_lnaOn == lna)
            return;
        m_attDb = a;
        m_lnaOn = lna;
        m_attSet = true;
    }
    if (m_hDev)
        sendUcp();
}

void MicronUsb::setBs0(qint64 centerHz, int rate)
{
    if (std::llabs(centerHz) > 0xFFFFFFFFLL || rate < 0 || rate >= BS0_RATES)
        return;
    {
        QMutexLocker lock(&m_ctrlMutex);
        if (m_bs0Freq == std::llabs(centerHz) && m_bs0MirrorReq == (centerHz < 0) && m_bs0Rate == rate)
            return;
        m_bs0Freq = std::llabs(centerHz);
        m_bs0MirrorReq = centerHz < 0;
        m_bs0Rate = rate;
    }
    if (m_hDev)
        sendUcp();
}

void MicronUsb::setBs0Alternate(qint64 c0, qint64 c1, int rate)
{
    const bool on = rate >= 0 && rate < BS0_RATES && c0 > 0 && c1 > 0 && c0 <= 0xFFFFFFFFLL
                    && c1 <= 0xFFFFFFFFLL;
    bool send = false;
    {
        QMutexLocker lock(&m_ctrlMutex);
        if (!on) {
            if (!m_altOn)
                return;
            m_altOn = false;
            m_altFlag.store(false, std::memory_order_release);
            // The band scope stays on the half it is on until setBs0 moves
            // it; a frame after this is read the usual way (its echo) -- the
            // one in flight now was marked for the half set at its PN 0, not
            // the one it was captured on: not used.
            m_bs0SkipReq.store(1, std::memory_order_release);
            return;
        }
        if (m_altOn && m_altC[0] == c0 && m_altC[1] == c1 && m_altRate == rate)
            return;
        m_altOn = true;
        m_altC[0] = c0;
        m_altC[1] = c1;
        m_altRate = rate;
        m_altNext = 0;
        m_bs0Freq = c0;
        m_bs0MirrorReq = false;
        m_bs0Rate = rate;
        send = true;
        // The first frame whose PN 0 comes after this may have been captured
        // before it (this change is not made at a PN 0): it is not used.
        m_altFresh.store(true, std::memory_order_release);
        m_altFlag.store(true, std::memory_order_release);
    }
    if (send && m_hDev)
        sendUcp();
}

void MicronUsb::setBpfBypass(bool on)
{
    {
        QMutexLocker lock(&m_ctrlMutex);
        if (m_bpfBypassSet && m_bpfBypass == on)
            return;
        m_bpfBypass = on;
        m_bpfBypassSet = true;
    }
    qCInfo(lcHl2) << "MicronUsb: BPF bypass" << (on ? "on" : "off");
    if (m_hDev)
        sendUcp();
}

void MicronUsb::setBs0Period(int code)
{
    if (code < 0 || code > 2)
        return;
    {
        QMutexLocker lock(&m_ctrlMutex);
        if (m_bs0Period == code)
            return;
        m_bs0Period = code;
    }
    if (m_hDev)
        sendUcp();
}

bool MicronUsb::getBs0Frame(Bs0Frame* dst, quint32* lastNo)
{
    QMutexLocker lock(&m_bs0Mutex);
    if (m_bs0Queue.empty())
        return false;
    std::swap(*dst, m_bs0Queue.front());
    m_bs0Queue.pop_front();
    *lastNo = dst->no;
    return true;
}

bool MicronUsb::getCachedBs0Frame(int rate, Bs0Frame* dst)
{
    if (rate < 0 || rate >= BS0_RATES)
        return false;
    QMutexLocker lock(&m_bs0Mutex);
    if (m_bs0Cache[rate].no == 0)
        return false;
    *dst = m_bs0Cache[rate];
    return true;
}

// ---------------------------------------------------------------------------
// Reader thread
// ---------------------------------------------------------------------------

// No data from the device for 3 s (USB unplugged, power off ...): the handle
// is closed; the owner goes back to the stopped state, and the next open()
// opens the device as at the first start.
void MicronUsb::linkLost()
{
    qCWarning(lcHl2) << "MicronUsb: no data from the device for" << kLinkTimeoutMs
                     << "ms - connection lost";
    {
        QMutexLocker lock(&m_ftMutex);
        if (m_hDev)
            m_ftClose(m_hDev);    // may fail when the device is gone: the handle is dropped anyway
        m_hDev = nullptr;
    }
    m_adcClip = false;
    m_running = false;
    emit linkState(false, QStringLiteral("Micron-TRX: connection lost"));
}

void MicronUsb::run()
{
    std::vector<unsigned char> chunk(65536);   // build 938: up to the largest read size
    QElapsedTimer statTimer;
    statTimer.start();
    QElapsedTimer linkTimer;      // since the last data from the device
    linkTimer.start();

    while (m_running && m_hDev) {
        // Blocking read: returns when kReadChunk bytes are in or after the
        // read timeout (100 ms).
        // Build 938: a new USB request / read size (RX1 for the WB window),
        // set here, on the thread that reads.
        if (const int x = m_usbXferReq.exchange(0); x > 0) {
            m_ftSetUSBParameters(m_hDev, static_cast<quint32>(x), 1024);
            m_readChunk.store(x);
            qCInfo(lcHl2) << "MicronUsb: USB transfer / read size" << x << "bytes";
        }
        quint32 got = 0;
        const FT_STATUS st = m_ftRead(m_hDev, chunk.data(),
                                      static_cast<quint32>(m_readChunk.load()), &got);
        if (st != FT_OK) {
            qCWarning(lcHl2) << "MicronUsb: FT_Read failed, status" << st;
            QThread::msleep(100);
        } else if (got) {
            const unsigned before = m_rx0Ring.available();
            m_inBuf.insert(m_inBuf.end(), chunk.begin(), chunk.begin() + got);
            parse();
            {
                const qint64 t = nowUs(), prev = m_lastArrivalUs.load();
                if (prev > 0 && t - prev > m_stMaxGapUs.load())
                    m_stMaxGapUs = t - prev;   // the longest pause between two reads (the log)
                m_lastArrivalUs = t;
            }
            m_rxBytesTotal += got;
            if (m_rx0Ring.available() != before && !m_rx0Notified.exchange(true))
                emit rx0Data();   // build 921: once until the consumer's ackRx0Data()
            linkTimer.restart();
        }
        if (!m_streaming)
            linkTimer.restart();  // paused: no data expected
        else if (linkTimer.elapsed() >= kLinkTimeoutMs) {
            linkLost();           // the handle is closed, the reader ends here
            break;
        }

        if (m_stAcqNew.exchange(false))
            qCInfo(lcHl2) << "MicronUsb: clock mismatch measured"
                          << std::round(m_stAcqPpm.load() * 100.0f) / 100.0 << "ppm";

        if (statTimer.elapsed() >= 5000) {
            statTimer.restart();
            qCInfo(lcHl2).noquote()
                << "MicronUsb: reads: longest pause"
                << QString::number(static_cast<double>(m_stMaxGapUs.exchange(0)) / 1000.0, 'f', 1)
                << "ms | RX0 pkts" << m_stRx0Packets.exchange(0) << "seq lost" << m_stSeqLost.exchange(0)
                << "resync" << m_stLostSync.exchange(0) << "ring full" << m_stRingFull.exchange(0)
                << "underruns" << m_stUnderruns.exchange(0) << "dropped" << m_stDropped.exchange(0)
                << "clip" << m_stClip.exchange(0) << "| BS0 frames" << m_stBs0Frames.exchange(0)
                << "broken" << m_stBs0Broken.exchange(0) << "skipped" << m_stBs0Skipped.exchange(0)
                << "| fill" << m_stFill.load() << "target" << m_stTarget.load() << "ppm"
                << std::round(m_stPpm.load() * 100.0f) / 100.0;
        }
    }
}

void MicronUsb::parse()
{
    std::size_t pos = 0;
    const std::size_t n = m_inBuf.size();

    while (n - pos >= 11) {
        const unsigned char* p = &m_inBuf[pos];

        if (std::memcmp(p, kPreamble, 8) != 0) {
            // Lost sync: look for the next preamble.
            ++m_stLostSync;
            const auto it = std::search(m_inBuf.begin() + static_cast<std::ptrdiff_t>(pos) + 1,
                                        m_inBuf.end(), kPreamble, kPreamble + 8);
            if (it == m_inBuf.end())
                pos = n - 7;      // keep a possible partial preamble
            else
                pos = static_cast<std::size_t>(it - m_inBuf.begin());
            continue;
        }

        const int size = packetSize(p + 8);
        if (size == 0) {
            ++m_stLostSync;
            pos += 8;             // unknown command: skip the preamble and resync
            continue;
        }
        if (n - pos < static_cast<std::size_t>(size))
            break;                // wait for the rest of the packet

        if (!std::memcmp(p + 8, "RX0", 3))
            onRx0(p);
        else if (!std::memcmp(p + 8, "UCP", 3))
            onUcp(p);
        else if (!std::memcmp(p + 8, "BS0", 3))
            onBs0(p);
        else if (!std::memcmp(p + 8, "RX1", 3))
            onRx1(p);             // build 938: the WB window's captures
        // CDC: a later element (skipped by its size)

        pos += static_cast<std::size_t>(size);
    }

    m_inBuf.erase(m_inBuf.begin(), m_inBuf.begin() + static_cast<std::ptrdiff_t>(pos));
}

void MicronUsb::onRx0(const unsigned char* p)
{
    const int seq = p[11];
    if (m_seqReset.exchange(false))
        m_lastSeq = -1;
    if (m_lastSeq >= 0 && seq != ((m_lastSeq + 1) & 0xFF)) {
        ++m_stSeqLost;
        ++m_seqLostTotal;
    }
    m_lastSeq = seq;
    m_adcClip = (p[12] != 0);     // CLIP as it is (the FPGA makes its timing)
    if (p[12])
        ++m_stClip;
    ++m_stRx0Packets;
    ++m_rx0PacketsTotal;
    m_totalIn += kRxSamplesPerPacket;   // counted even with the ring full: the rate measurement

    if (m_rx0Ring.freeSpace() < static_cast<unsigned>(kRxSamplesPerPacket)) {
        ++m_stRingFull;           // the consumer is not reading (stopped or too slow)
        return;
    }

    // 82 pairs: I2 I1 I0 Q2 Q1 Q0, 24-bit two's complement, MSB first.
    // MicronSDR pushes (Q, I) and its DSP takes the right channel as I and the
    // left as Q again: the receiver sees I + jQ as the device sends them. The
    // ring here holds (I, Q) directly.
    const unsigned char* d = p + 16;
    for (int k = 0; k < kRxSamplesPerPacket; ++k, d += 6) {
        const qint32 i = static_cast<qint32>((static_cast<quint32>(d[0]) << 24)
                                             | (static_cast<quint32>(d[1]) << 16)
                                             | (static_cast<quint32>(d[2]) << 8)) >> 8;
        const qint32 q = static_cast<qint32>((static_cast<quint32>(d[3]) << 24)
                                             | (static_cast<quint32>(d[4]) << 16)
                                             | (static_cast<quint32>(d[5]) << 8)) >> 8;
        m_rx0Ring.push(static_cast<float>(i) * kRxScale, static_cast<float>(q) * kRxScale);
    }
}

// BS0: one frame = 13 packets with the same SN, PN 0..12; 4096 12-bit log
// bins (protocol 3.2).
void MicronUsb::onBs0(const unsigned char* p)
{
    const int sn = p[11];
    const int pn = p[12];
    const bool half = (p[13] == 1);
    const int packets = half ? kBs0PacketsHalf : kBs0Packets;
    const int bytes = half ? kBs0BytesHalf : kBs0Bytes;
    if (pn >= packets)
        return;

    if (sn != m_bs0Sn || half != m_bs0Half) {
        if (m_bs0Mask != 0)
            ++m_stBs0Broken;      // the previous frame did not complete
        m_bs0Sn = sn;
        m_bs0Half = half;
        m_bs0Mask = 0;
    }
    const int offset = pn * kBs0Payload;
    int len = bytes - offset;
    if (len > kBs0Payload)
        len = kBs0Payload;
    std::memcpy(&m_bs0Raw[static_cast<std::size_t>(offset)], p + 16, static_cast<std::size_t>(len));
    m_bs0Mask |= 1u << pn;
    if (pn == 0 && m_altFlag.load(std::memory_order_acquire)) {
        // Build 945: this frame was captured with the settings the device
        // reports now (set at the previous frame's PN 0, ~one period ago);
        // the next half goes out at once -- the next frame's capture has not
        // begun, this one's ended 5-7 ms ago (the FPGA's rule).
        const bool fresh = m_altFresh.exchange(false);   // the first after the start: not used
        m_bs0TagValid = !fresh && m_echoBs0Rate >= 0 && !m_echoBs0Mirror;
        m_bs0TagFreq = m_echoBs0Freq;
        m_bs0TagRate = m_echoBs0Rate;
        bool send = false;
        {
            QMutexLocker lock(&m_ctrlMutex);
            if (m_altOn) {
                m_altNext ^= 1;
                m_bs0Freq = m_altC[m_altNext];
                m_bs0MirrorReq = false;
                m_bs0Rate = m_altRate;
                send = true;
            }
        }
        if (send && m_hDev)
            sendUcp();
    }

    if (m_bs0Mask != (1u << packets) - 1)
        return;
    m_bs0Mask = 0;

    // The settings of this frame are not known for sure: right after a
    // change, or before the first UCP of the device. (Build 945: in the
    // alternation, the mark taken at PN 0 -- or the frame is not used.)
    const bool alt = m_altFlag.load(std::memory_order_acquire);
    if (const int q = m_bs0SkipReq.exchange(0); q > 0)
        m_bs0SkipFrames = std::max(m_bs0SkipFrames, q);   // build 945: the alternation ended
    if (m_echoBs0Rate < 0 || m_bs0SkipFrames > 0 || (alt && !m_bs0TagValid)) {
        if (m_bs0SkipFrames > 0)
            --m_bs0SkipFrames;
        ++m_stBs0Skipped;
        return;
    }

    // A complete frame: W2 W1 W0 -> two bins. FPGA scale (the noise floor at
    // the same place at every rate): value = bin / 24 + 6 - 171.3; true dBFS
    // = value + 3 * rate.
    const float offsetDb = 6.0f - 171.3f;
    QMutexLocker lock(&m_bs0Mutex);
    std::vector<float>& frame = m_bs0Last.db;
    const unsigned char* w = m_bs0Raw.data();
    if (!half) {
        for (int a = 0; a < BS0_BINS / 2; ++a, w += 3) {
            const int b0 = (w[0] << 4) | (w[1] >> 4);
            const int b1 = ((w[1] & 0x0F) << 8) | w[2];
            const int k = kBs0Mirror ? BS0_BINS - 1 - 2 * a : 2 * a;
            const int k1 = kBs0Mirror ? k - 1 : k + 1;
            frame[static_cast<std::size_t>(k)] = static_cast<float>(b0) / 24.0f + offsetDb;
            frame[static_cast<std::size_t>(k1)] = static_cast<float>(b1) / 24.0f + offsetDb;
        }
    } else {
        // 2048 bins (1024 words): every bin into two adjacent 4096-bins (the
        // exact power, the noise statistics as they are); the frame is then
        // half a 4096-bin to the right, the reader corrects the centre.
        for (int a = 0; a < BS0_BINS / 4; ++a, w += 3) {
            const int b0 = (w[0] << 4) | (w[1] >> 4);
            const int b1 = ((w[1] & 0x0F) << 8) | w[2];
            const float v0 = static_cast<float>(b0) / 24.0f + offsetDb;
            const float v1 = static_cast<float>(b1) / 24.0f + offsetDb;
            int j0 = 2 * a, j1 = 2 * a + 1;   // 2048-bin numbers
            if (kBs0Mirror) {
                j0 = BS0_BINS / 2 - 1 - j0;
                j1 = BS0_BINS / 2 - 1 - j1;
            }
            frame[static_cast<std::size_t>(2 * j0)] = frame[static_cast<std::size_t>(2 * j0 + 1)] = v0;
            frame[static_cast<std::size_t>(2 * j1)] = frame[static_cast<std::size_t>(2 * j1 + 1)] = v1;
        }
    }
    if (m_echoBs0Mirror)
        std::reverse(frame.begin(), frame.end());   // the spectrum at -f = the spectrum at +f
    m_bs0Last.mirrored = m_echoBs0Mirror;
    m_bs0Last.centerHz = m_echoBs0Mirror ? -m_echoBs0Freq : m_echoBs0Freq;
    m_bs0Last.rate = m_echoBs0Rate;
    if (alt) {   // build 945: the settings at the frame's PN 0
        m_bs0Last.mirrored = false;
        m_bs0Last.centerHz = m_bs0TagFreq;
        m_bs0Last.rate = m_bs0TagRate;
        m_bs0TagValid = false;
    }
    if (m_bs0Last.rate < 0 || m_bs0Last.rate >= BS0_RATES)
        return;
    m_bs0Last.att = m_echoAtt;
    m_bs0Last.lna = m_echoLna;
    m_bs0Last.no = ++m_bs0FrameNo;
    if (m_bs0Last.no == 0)        // 0 means "no frame"
        m_bs0Last.no = ++m_bs0FrameNo;
    m_bs0Last.timeMs = monoMs();
    m_bs0Last.half = half;
    m_bs0Cache[m_bs0Last.rate] = m_bs0Last;
    m_bs0Queue.push_back(m_bs0Last);
    while (m_bs0Queue.size() > kBs0QueueMax)
        m_bs0Queue.pop_front();
    ++m_stBs0Frames;
}

void MicronUsb::onRx1(const unsigned char* p)
{
    const int seq = p[11];
    if (m_rx1LastSeq >= 0 && seq != ((m_rx1LastSeq + 1) & 0xFF))
        ++m_rx1SeqLostTotal;
    m_rx1LastSeq = seq;
    if (!m_capArmedFlag.load(std::memory_order_acquire))
        return;
    bool done = false;
    {
        QMutexLocker lock(&m_capMutex);
        if (!m_capArmed)
            return;
        if (m_capWaitEcho && (m_echoRx1Freq != m_capFreq || m_echoRx1Rate != m_capRate))
            return;               // the device does not run the new settings yet
        int k = 0;
        if (m_capSkipped < m_capSettle) {
            k = std::min(kRxSamplesPerPacket, m_capSettle - m_capSkipped);
            m_capSkipped += k;
        }
        const unsigned char* d = p + 16 + 6 * k;
        for (; k < kRxSamplesPerPacket && static_cast<int>(m_capI.size()) < m_capCount; ++k, d += 6) {
            const qint32 i = static_cast<qint32>((static_cast<quint32>(d[0]) << 24)
                                                 | (static_cast<quint32>(d[1]) << 16)
                                                 | (static_cast<quint32>(d[2]) << 8)) >> 8;
            const qint32 q = static_cast<qint32>((static_cast<quint32>(d[3]) << 24)
                                                 | (static_cast<quint32>(d[4]) << 16)
                                                 | (static_cast<quint32>(d[5]) << 8)) >> 8;
            m_capI.push_back(static_cast<float>(i) * kRxScale);
            m_capQ.push_back(static_cast<float>(q) * kRxScale);
        }
        if (static_cast<int>(m_capI.size()) >= m_capCount) {
            m_capArmed = false;
            m_capArmedFlag.store(false, std::memory_order_release);
            m_capReady = true;
            done = true;
        }
    }
    if (done)
        emit rx1Captured();
}

void MicronUsb::setRx1(bool on, int rate)
{
    rate = std::clamp(rate, 0, BS0_RATES - 1);
    bool scp = false;
    {
        QMutexLocker lock(&m_ctrlMutex);
        if (m_rx1On == on && m_rx1Rate == rate)
            return;
        scp = m_rx1On != on;
        m_rx1On = on;
        m_rx1Rate = rate;
    }
    qCInfo(lcHl2) << "MicronUsb: RX1" << (on ? "on," : "off,") << bs0SpanHz(rate) / 1000 << "kHz";
    if (m_hDev) {
        sendUcp();                // the rate first
        if (scp)
            sendScp(true);
    }
}

void MicronUsb::setRx1Freq(qint64 hz)
{
    if (hz < 0 || hz > 0xFFFFFFFFLL)
        return;
    {
        QMutexLocker lock(&m_ctrlMutex);
        if (m_rx1Freq == hz)
            return;
        m_rx1Freq = hz;
    }
    if (m_hDev)
        sendUcp();
}

void MicronUsb::setUsbTransfer(int bytes)
{
    m_usbXferReq.store(std::clamp(bytes, 1024, 65536));
}

void MicronUsb::armRx1Capture(qint64 freqHz, int rate, int settle, int count, bool waitEcho)
{
    QMutexLocker lock(&m_capMutex);
    m_capFreq = freqHz;
    m_capRate = rate;
    m_capSettle = std::max(0, settle);
    m_capSkipped = 0;
    m_capCount = std::max(1, count);
    m_capWaitEcho = waitEcho;
    m_capI.clear();
    m_capQ.clear();
    m_capI.reserve(static_cast<std::size_t>(m_capCount));
    m_capQ.reserve(static_cast<std::size_t>(m_capCount));
    m_capReady = false;
    m_capArmed = true;
    m_capArmedFlag.store(true, std::memory_order_release);
}

void MicronUsb::disarmRx1Capture()
{
    QMutexLocker lock(&m_capMutex);
    m_capArmed = false;
    m_capReady = false;
    m_capArmedFlag.store(false, std::memory_order_release);
    // Build 943: the capture buffers given back (up to 2 x 64 K samples).
    std::vector<float>().swap(m_capI);
    std::vector<float>().swap(m_capQ);
}

bool MicronUsb::takeRx1Capture(std::vector<float>& i, std::vector<float>& q, qint64* freqHz)
{
    QMutexLocker lock(&m_capMutex);
    if (!m_capReady)
        return false;
    m_capReady = false;
    i.swap(m_capI);
    q.swap(m_capQ);
    m_capI.clear();
    m_capQ.clear();
    if (freqHz)
        *freqHz = m_capFreq;
    return true;
}

void MicronUsb::onUcp(const unsigned char* p)
{
    // Build 938: the RX1 settings the device really uses.
    m_echoRx1Freq = (static_cast<qint64>(p[UCP_RX1_FREQ]) << 24)
                  | (static_cast<qint64>(p[UCP_RX1_FREQ + 1]) << 16)
                  | (static_cast<qint64>(p[UCP_RX1_FREQ + 2]) << 8)
                  | static_cast<qint64>(p[UCP_RX1_FREQ + 3]);
    m_echoRx1Rate = p[UCP_RX1_RATE];
    // The band scope settings the device really uses.
    const qint64 f = (static_cast<qint64>(p[UCP_BS0_FREQ]) << 24)
                   | (static_cast<qint64>(p[UCP_BS0_FREQ + 1]) << 16)
                   | (static_cast<qint64>(p[UCP_BS0_FREQ + 2]) << 8)
                   | static_cast<qint64>(p[UCP_BS0_FREQ + 3]);
    const int r = p[UCP_BS0_RATE];
    if (r < BS0_RATES && (f != m_echoBs0Freq || r != m_echoBs0Rate)
        && m_altFlag.load(std::memory_order_acquire)) {
        // Build 945: in the alternation a change is made at a frame's PN 0
        // and the frames are marked there -- nothing dropped for it.
        m_echoBs0Freq = f;
        m_echoBs0Rate = r;
    } else if (r < BS0_RATES && (f != m_echoBs0Freq || r != m_echoBs0Rate)) {
        m_echoBs0Freq = f;
        m_echoBs0Rate = r;
        m_bs0Mask = 0;            // the frame being assembled dropped
        m_bs0SkipFrames = m_bs0SkipOnChange.load();   // and the next complete one(s): maybe of
                                                      // the old settings (build 934: settable)
    }
    // The attenuator / LNA the device uses: after a change the same -- the
    // frame being assembled and the next one may be (partly) of the old level.
    {
        const int a = p[UCP_ATT];
        const bool l = p[UCP_LNA] != 0;
        if (a != m_echoAtt || l != m_echoLna) {
            if (m_echoAtt >= 0) {
                m_bs0Mask = 0;
                m_bs0SkipFrames = std::max(m_bs0SkipFrames, 1);
            }
            m_echoAtt = a;
            m_echoLna = l;
            m_echoAttLna = (a & 0xFF) | (l ? 0x100 : 0);
            m_echoAttMs = monoMs();
        }
    }
    {
        // The device knows only |centre|: the frames of the requested |centre|
        // are read with the requested sign.
        QMutexLocker lock(&m_ctrlMutex);
        if (f == m_bs0Freq)
            m_echoBs0Mirror = m_bs0MirrorReq;
    }

    bool first = false;
    {
        QMutexLocker lock(&m_ctrlMutex);
        if (!m_gotDefaults) {
            std::memcpy(m_ctrl, p, sizeof(m_ctrl));   // the device's defaults: the base of our UCP
            m_gotDefaults = true;
            first = true;
            m_fw = QString::fromLatin1(reinterpret_cast<const char*>(p) + UCP_FW_PREFIX, 4)
                 + QString::fromLatin1(reinterpret_cast<const char*>(p) + UCP_FW_VERSION, 3);
        }
    }
    if (first) {
        const QString fw = QString::fromLatin1(reinterpret_cast<const char*>(p) + UCP_FW_PREFIX, 4)
                         + QString::fromLatin1(reinterpret_cast<const char*>(p) + UCP_FW_VERSION, 3);
        qCInfo(lcHl2) << "MicronUsb: device defaults received, firmware" << fw
                      << "ATT" << static_cast<int>(p[UCP_ATT]) << "dB, LNA" << static_cast<int>(p[UCP_LNA])
                      << ", BPF bypass" << static_cast<int>(p[UCP_BPF_BYPASS]);
        emit deviceInfo(deviceText());
        sendUcp();                // our RX0 frequency and rate, the band scope
    }
}

// ---------------------------------------------------------------------------
// The consumer
// ---------------------------------------------------------------------------

void MicronUsb::setRxMargin(int samples)
{
    samples = std::clamp(samples, 256, 8192);
    if (m_rxMarginSmp.exchange(samples) != samples)
        m_rxResync = true;
}

void MicronUsb::resetResampler()
{
    // HIST zero samples of history, the next output at the first new sample
    std::fill(m_lbI.begin(), m_lbI.begin() + kRsHist, 0.0f);
    std::fill(m_lbQ.begin(), m_lbQ.begin() + kRsHist, 0.0f);
    m_lbLen = kRsHist;
    m_rsPos = kRsHist;
    m_rsErrLp = m_rsErrLp2 = 0;
    m_rsTargetAdj = 0;
    m_rsRatio = 1.0 + m_rsInteg;
    m_prefilling = true;
    m_acqActive = false;
}

int MicronUsb::popRx0(float* pI, float* pQ, int max)
{
    if (max <= 0)
        return 0;
    const int n = std::min(max, static_cast<int>(m_rx0Ring.available()));
    if (n <= 0)
        return 0;
    m_rx0Ring.pop(pI, pQ, static_cast<unsigned>(n));
    if (m_rx0Mirror) {
        for (int k = 0; k < n; ++k)
            pQ[k] = -pQ[k];
    }
    return n;
}

int MicronUsb::readRx0(float* pI, float* pQ, int count)
{
    if (count <= 0)
        return 0;
    if (count > kRsLbSize / 4)
        count = kRsLbSize / 4;

    if (m_rxResync.exchange(false))
        resetResampler();         // the margin changed: fill to the new target
    const int target = 2 * count + m_rxMarginSmp.load();   // the wanted fill, samples
    int avail = (m_running && m_hDev) ? static_cast<int>(m_rx0Ring.available()) : 0;

    // The USB data come in bursts: count the samples the device has made
    // since the last burst ("virtual" samples). Without this the saw-tooth of
    // the fill would modulate the ratio (frequency modulation of the spectrum).
    double virt = static_cast<double>(nowUs() - m_lastArrivalUs.load()) * 1e-6 * kRsFs;
    if (virt < 0)
        virt = 0;
    if (virt > kRsBurstMax)
        virt = kRsBurstMax;
    int fill = avail + static_cast<int>(m_lbLen - m_rsPos);   // samples not used yet
    m_stFill = fill;
    m_stTarget = target;

    // Every decision uses the loop's value: fill + virtual samples.
    int fillV = fill + static_cast<int>(virt);

    if (m_prefilling) {
        if (fillV < target) {
            std::memset(pI, 0, sizeof(float) * static_cast<std::size_t>(count));
            std::memset(pQ, 0, sizeof(float) * static_cast<std::size_t>(count));
            return 0;
        }
        m_prefilling = false;
        m_rsErrLp = m_rsErrLp2 = 0;

        // Data kept coming meanwhile: start exactly at the target, otherwise
        // the loop starts with a large error and a large ratio step.
        int excess = fillV - target;
        if (excess > avail)
            excess = avail;
        if (excess > 0) {
            m_rx0Ring.skip(static_cast<unsigned>(excess));
            avail -= excess;
            fill -= excess;
            fillV -= excess;
        }

        m_acqActive = true;       // start measuring the clock mismatch
        m_acqIn0 = m_totalIn.load();
        m_acqVirt0 = virt;
        m_acqOut = 0;
        m_acqN = m_acqSx = m_acqSy = m_acqSxx = m_acqSxy = 0;
    }

    // Acquisition: (played, received) points; at the end the slope - 1 is the
    // clock mismatch, loaded into the integral of the loop.
    if (m_acqActive) {
        const double x = m_acqOut;
        const double y = static_cast<double>(static_cast<unsigned>(m_totalIn.load() - m_acqIn0))
                       + (virt - m_acqVirt0);
        m_acqN += 1;
        m_acqSx += x;
        m_acqSy += y;
        m_acqSxx += x * x;
        m_acqSxy += x * y;

        if (m_acqOut >= kRsAcqTime * kRsFs) {
            const double den = m_acqN * m_acqSxx - m_acqSx * m_acqSx;
            if (den > 0) {
                double mism = (m_acqN * m_acqSxy - m_acqSx * m_acqSy) / den - 1.0;
                mism = std::clamp(mism, -kRsMaxDev, kRsMaxDev);
                m_rsInteg = mism;
                // The fill moved a little while the old estimate was used:
                // the present level becomes the reference.
                m_rsTargetAdj = m_rsErrLp2;
                m_rsErrLp = m_rsErrLp2 = 0;
                m_stAcqPpm = static_cast<float>(mism * 1e6);
                m_stAcqNew = true;
            }
            m_acqActive = false;
        }
    }

    // Far too much data (the consumer stalled): drop the excess, the loop again.
    if (fillV > target + kRsDrop) {
        int drop = fillV - target;
        if (drop > avail)
            drop = avail;
        m_rx0Ring.skip(static_cast<unsigned>(drop));
        m_stDropped += static_cast<unsigned>(drop);
        avail -= drop;
        fill -= drop;
        fillV -= drop;
        m_rsErrLp = m_rsErrLp2 = 0;
    }

    // PI loop with two low passes: ratio > 1 consumes faster when the fill grows.
    const double dt = count / kRsFs;
    const double a = dt / (kRsLpTau + dt);
    m_rsErrLp += (fill + virt - target - m_rsTargetAdj - m_rsErrLp) * a;   // fill + virt, not rounded
    m_rsErrLp2 += (m_rsErrLp - m_rsErrLp2) * a;
    m_rsInteg += kRsKp / kRsTi * m_rsErrLp2 * dt;
    m_rsInteg = std::clamp(m_rsInteg, -kRsMaxDev, kRsMaxDev);
    const double dev = std::clamp(kRsKp * m_rsErrLp2 + m_rsInteg, -kRsMaxDev, kRsMaxDev);
    m_rsRatio = 1.0 + dev;
    m_stPpm = static_cast<float>(dev * 1e6);

    // Take from the ring what this block needs.
    int need = static_cast<int>(m_rsPos + (count - 1) * m_rsRatio) + kRsTaps / 2 + 1;
    if (need > kRsLbSize)
        need = kRsLbSize;
    if (need > m_lbLen) {
        int take = need - m_lbLen;
        if (take > avail)
            take = avail;
        m_rx0Ring.pop(&m_lbI[static_cast<std::size_t>(m_lbLen)], &m_lbQ[static_cast<std::size_t>(m_lbLen)],
                      static_cast<unsigned>(take));
        m_lbLen += take;
    }

    // Interpolate (a negative frequency: Q negated = the mirror image).
    const float qSign = m_rx0Mirror ? -1.0f : 1.0f;
    int n = 0;
    for (; n < count; ++n) {
        const int ip = static_cast<int>(m_rsPos);
        if (ip + kRsTaps / 2 >= m_lbLen)
            break;                // not enough input
        const double phase = (m_rsPos - ip) * kRsPhases;
        const int p = static_cast<int>(phase);
        const float fr = static_cast<float>(phase - p);
        const float* t0 = &m_firTab[static_cast<std::size_t>(p * kRsTaps)];
        const float* td = &m_firDiff[static_cast<std::size_t>(p * kRsTaps)];
        const float* xi = &m_lbI[static_cast<std::size_t>(ip - kRsHist)];
        const float* xq = &m_lbQ[static_cast<std::size_t>(ip - kRsHist)];
        float accI = 0, accQ = 0;
        for (int k = 0; k < kRsTaps; ++k) {
            const float h = t0[k] + fr * td[k];
            accI += h * xi[k];
            accQ += h * xq[k];
        }
        pI[n] = accI;
        pQ[n] = qSign * accQ;
        m_rsPos += m_rsRatio;
    }

    if (n < count) {
        std::memset(pI + n, 0, sizeof(float) * static_cast<std::size_t>(count - n));
        std::memset(pQ + n, 0, sizeof(float) * static_cast<std::size_t>(count - n));
        ++m_stUnderruns;
        ++m_stUnderrunsTotal;
        resetResampler();
        return n;
    }

    // Drop the used samples, keep HIST of history.
    const int used = static_cast<int>(m_rsPos) - kRsHist;
    if (used > 0) {
        std::memmove(&m_lbI[0], &m_lbI[static_cast<std::size_t>(used)],
                     sizeof(float) * static_cast<std::size_t>(m_lbLen - used));
        std::memmove(&m_lbQ[0], &m_lbQ[static_cast<std::size_t>(used)],
                     sizeof(float) * static_cast<std::size_t>(m_lbLen - used));
        m_lbLen -= used;
        m_rsPos -= used;
    }
    if (m_acqActive)
        m_acqOut += count;
    return n;
}

} // namespace AetherSDR::micron
