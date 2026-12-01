// MicronSDR branch, build 921: the Micron-TRX under Hl2Backend. See
// MicronTransport.h.

#include "MicronTransport.h"

#include "MicronUsb.h"

#include "core/LogManager.h"

#include <algorithm>

namespace AetherSDR::micron {

namespace {
// The most samples drained into one block (the whole ring of MicronUsb).
constexpr int kMaxDrain = 65536;
}

MicronTransport::MicronTransport(QObject* parent)
    : anan::P2Transport(parent)
{
    m_usb = new MicronUsb(nullptr);
    // The reader thread posts; the slot runs where this object lives (the I/O
    // thread once Hl2Backend has moved it there).
    connect(m_usb, &MicronUsb::rx0Data, this, [this] { drainRx0(); }, Qt::QueuedConnection);
    connect(m_usb, &MicronUsb::linkState, this,
            [this](bool up, QString info) { onUsbLinkState(up, info); }, Qt::QueuedConnection);
    connect(m_usb, &MicronUsb::deviceInfo, this, [](QString text) {
        qCInfo(lcHl2).noquote() << "Micron-TRX:" << text;
    }, Qt::QueuedConnection);
    m_i.resize(kMaxDrain);
    m_q.resize(kMaxDrain);
}

MicronTransport::~MicronTransport()
{
    delete m_usb;   // closes the device and joins its reader
    m_usb = nullptr;
}

std::uint32_t MicronTransport::heldReceiverMask() const noexcept
{
    return micronMode() ? 0u : anan::P2Transport::heldReceiverMask();
}

QList<hl2::MetisClient::Discovered> MicronTransport::discover(int timeoutMs,
                                                              const QHostAddress& broadcast,
                                                              quint16 port)
{
    if (micronMode())
        return {};   // no network probe for a USB device
    return anan::P2Transport::discover(timeoutMs, broadcast, port);
}

bool MicronTransport::start(const hl2::MetisClient::Params& params)
{
    if (!micronMode())
        return anan::P2Transport::start(params);

    m_lastError.clear();
    m_up = false;
    m_rx0Hz = params.rxFrequencyHz;
    // Build 925: RX0 and the band scope start on the connect frequency, the
    // band scope at 384 kHz; Hl2Backend moves both from the first shift / pan
    // state on. Frames every 25 ms, as MicronSDR runs it (UCP 41 = 2).
    m_scopeHz = params.rxFrequencyHz;
    m_scopeRate = 3;
    m_usb->setRx0Freq(static_cast<qint64>(params.rxFrequencyHz));
    m_usb->setBs0(static_cast<qint64>(m_scopeHz), m_scopeRate);
    m_usb->setBs0Period(2);
    m_usb->setAttLna(anan::P2Transport::attenuationForLnaGainDb(params.lnaGainDb), false);
    QString info;
    if (!m_usb->open(&info)) {
        m_lastError = info;
        qCWarning(lcHl2).noquote() << "Micron-TRX: open failed -" << info;
        return false;
    }
    m_counterClock.restart();
    qCInfo(lcHl2).noquote() << "Micron-TRX: started," << info << "- RX0"
                            << params.rxFrequencyHz << "Hz, 48 kHz, one receiver";
    return true;
}

void MicronTransport::stop()
{
    if (!micronMode() && !m_usb->isOpen()) {
        anan::P2Transport::stop();
        return;
    }
    m_usb->close();
    if (m_up) {
        m_up = false;
        emit linkDown();
    }
}

void MicronTransport::drainRx0()
{
    m_usb->ackRx0Data();   // before the drain: what arrives meanwhile posts again
    if (!micronMode() || !m_usb->isOpen())
        return;
    const int n = m_usb->popRx0(m_i.data(), m_q.data(), kMaxDrain);
    if (n <= 0)
        return;
    m_blocks.resize(1);
    auto& block = m_blocks[0];
    block.resize(static_cast<std::size_t>(n));
    // Conjugated: the HPSDR wire's sign (see the header).
    for (int k = 0; k < n; ++k)
        block[static_cast<std::size_t>(k)] = std::complex<float>(m_i[static_cast<std::size_t>(k)],
                                                                 -m_q[static_cast<std::size_t>(k)]);
    if (!m_up) {
        m_up = true;
        emit linkUp();
    }
    emit iqBlockReady(m_blocks[0]);
    emit iqBlocksReady(m_blocks);
    drainScope();
    if (m_counterClock.isValid() && m_counterClock.elapsed() >= 1000) {
        m_counterClock.restart();
        publishCounters();
    }
}

void MicronTransport::drainScope()
{
    MicronUsb::Bs0Frame f;
    quint32 no = 0;
    while (m_usb->getBs0Frame(&f, &no)) {
        if (f.rate < 0 || f.db.size() != static_cast<std::size_t>(MicronUsb::BS0_BINS))
            continue;
        const double span = static_cast<double>(MicronUsb::bs0SpanHz(f.rate));
        // MicronSDR (micronsdr.cpp, the main timer): a 2048-bin frame (every
        // bin twice) sits half a 4096-bin high, its centre is that much lower;
        // a mirrored one (negative centre, bins reversed) one bin (+ that half
        // bin) higher.
        double centre = static_cast<double>(f.centerHz);
        if (f.mirrored)
            centre += span / 4096.0 + (f.half ? span / 8192.0 : 0.0);
        else if (f.half)
            centre -= span / 8192.0;
        emit micronScopeFrame(QList<float>(f.db.begin(), f.db.end()), centre, span, f.rate);
    }
}

void MicronTransport::setMicronRx0Hz(std::uint32_t hz)
{
    if (!micronMode() || hz == m_rx0Hz)
        return;
    m_rx0Hz = hz;
    m_usb->setRx0Freq(static_cast<qint64>(hz));
}

void MicronTransport::setMicronScope(std::uint32_t centerHz, int rate)
{
    if (!micronMode() || rate < 0 || rate >= MicronUsb::BS0_RATES)
        return;
    m_scopeHz = centerHz;
    m_scopeRate = rate;
    m_usb->setBs0(static_cast<qint64>(centerHz), rate);   // change-gated there
}

void MicronTransport::publishCounters()
{
    hl2::MetisClient::LinkCounters c;
    c.rxBytes = m_usb->rxBytesTotal();
    c.rxPackets = m_usb->rx0PacketsTotal();
    c.drops = m_usb->seqLostTotal();
    c.localEndpoint = QStringLiteral("USB");
    emit linkCountersUpdated(c);
}

void MicronTransport::onUsbLinkState(bool up, const QString& info)
{
    if (up || !micronMode())
        return;
    qCWarning(lcHl2).noquote() << "Micron-TRX:" << info;
    if (m_up) {
        m_up = false;
        emit linkDown();
    }
}

// ---- receive controls ----

void MicronTransport::setRxFrequencyHz(std::uint32_t hz)
{
    if (!micronMode()) {
        anan::P2Transport::setRxFrequencyHz(hz);
        return;
    }
    setRxFrequencyHz(0, hz);
}

void MicronTransport::setRxFrequencyHz(int rxIndex, std::uint32_t hz)
{
    if (!micronMode()) {
        anan::P2Transport::setRxFrequencyHz(rxIndex, hz);
        return;
    }
    if (rxIndex != 0)
        return;   // one receiver
    // Build 925: receiver 1's "NCO" is the band scope's centre (RX0 is
    // setMicronRx0Hz).
    m_scopeHz = hz;
    m_usb->setBs0(static_cast<qint64>(hz), m_scopeRate);
}

void MicronTransport::setSampleRate(hl2::SampleRate rate)
{
    if (!micronMode())
        anan::P2Transport::setSampleRate(rate);
    // Micron: RX0 is always 48 kHz.
}

void MicronTransport::setReceiverCount(int count)
{
    if (!micronMode())
        anan::P2Transport::setReceiverCount(count);
}

void MicronTransport::setLnaGainDb(int db)
{
    if (!micronMode()) {
        anan::P2Transport::setLnaGainDb(db);
        return;
    }
    m_usb->setAttLna(anan::P2Transport::attenuationForLnaGainDb(db), false);
}

void MicronTransport::setBandFilter(int ocFilterByte)
{
    if (!micronMode())
        anan::P2Transport::setBandFilter(ocFilterByte);
}

void MicronTransport::setDitherRandomBits(bool dither, bool random)
{
    if (!micronMode())
        anan::P2Transport::setDitherRandomBits(dither, random);
}

void MicronTransport::setLocalCodec(bool present)
{
    if (!micronMode())
        anan::P2Transport::setLocalCodec(present);
}

void MicronTransport::submitSpeakerAudio(const QByteArray& interleavedInt16)
{
    if (!micronMode())
        anan::P2Transport::submitSpeakerAudio(interleavedInt16);
}

void MicronTransport::clearSpeakerAudio()
{
    if (!micronMode())
        anan::P2Transport::clearSpeakerAudio();
}

void MicronTransport::setCl1RefClock(bool externalRef)
{
    if (!micronMode())
        anan::P2Transport::setCl1RefClock(externalRef);
}

void MicronTransport::setAtuTuneRequest(bool request)
{
    if (!micronMode())
        anan::P2Transport::setAtuTuneRequest(request);
}

void MicronTransport::setIoBoardTxFrequencyHz(quint64 hz)
{
    if (!micronMode())
        anan::P2Transport::setIoBoardTxFrequencyHz(hz);
}

void MicronTransport::requestPipelineReset()
{
    if (!micronMode())
        anan::P2Transport::requestPipelineReset();
}

bool MicronTransport::requestRegister(int addr, quint32 data, bool subsystemRead)
{
    if (!micronMode())
        return anan::P2Transport::requestRegister(addr, data, subsystemRead);
    return false;
}

void MicronTransport::requestIoBoardStatus()
{
    if (!micronMode())
        anan::P2Transport::requestIoBoardStatus();
}

void MicronTransport::setBandscopeEnabled(bool on)
{
    if (!micronMode())
        anan::P2Transport::setBandscopeEnabled(on);
}

void MicronTransport::requestBandscopeFrame()
{
    if (!micronMode())
        anan::P2Transport::requestBandscopeFrame();
}

// ---- transmit: not in the Micron mode yet (a later element) ----

void MicronTransport::setMox(bool keyed, const TxCoordinator::Operation& operation)
{
    if (!micronMode())
        anan::P2Transport::setMox(keyed, operation);
}

void MicronTransport::setCwMox(bool keyed, const TxCoordinator::Operation& operation)
{
    if (!micronMode())
        anan::P2Transport::setCwMox(keyed, operation);
}

void MicronTransport::setTxFrequencyHz(std::uint32_t hz)
{
    if (!micronMode())
        anan::P2Transport::setTxFrequencyHz(hz);
}

void MicronTransport::setTxDriveLevel(int level)
{
    if (!micronMode())
        anan::P2Transport::setTxDriveLevel(level);
}

void MicronTransport::setCwKeyDown(bool down, const TxCoordinator::Operation& operation)
{
    if (!micronMode())
        anan::P2Transport::setCwKeyDown(down, operation);
}

void MicronTransport::queueHostCwText(const std::vector<std::pair<bool, int>>& units, int wpm,
                                      int hangMs, const TxCoordinator::Operation& operation)
{
    if (!micronMode()) {
        anan::P2Transport::queueHostCwText(units, wpm, hangMs, operation);
        return;
    }
    emit hostCwTextDone();   // nothing is keyed: the text is "out" at once
}

void MicronTransport::abortHostCwText()
{
    if (!micronMode())
        anan::P2Transport::abortHostCwText();
}

void MicronTransport::clearCwKeying()
{
    if (!micronMode())
        anan::P2Transport::clearCwKeying();
}

void MicronTransport::queueTxIq(std::span<const std::complex<float>> iq,
                                const TxCoordinator::Context& context)
{
    if (!micronMode())
        anan::P2Transport::queueTxIq(iq, context);
}

void MicronTransport::flushTxIq()
{
    if (!micronMode())
        anan::P2Transport::flushTxIq();
}

void MicronTransport::setTxTestTone(double offsetHz, double amplitude,
                                    const TxCoordinator::Operation& operation)
{
    if (!micronMode())
        anan::P2Transport::setTxTestTone(offsetHz, amplitude, operation);
}

} // namespace AetherSDR::micron
