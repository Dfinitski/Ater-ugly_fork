// MicronSDR branch, build 921: the Micron-TRX under Hl2Backend. See
// MicronTransport.h.

#include "MicronTransport.h"

#include "MicronUsb.h"

#include "core/dsp/WdspChannel.h"

#include <fftw3.h>

#include "core/LogManager.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR::micron {

namespace {
// The most samples drained into one block (the whole ring of MicronUsb).
constexpr int kMaxDrain = 65536;
// Build 934: the ADC's first Nyquist zone, 76.8 MHz clock (MRX / MNP firmware).
constexpr double kSweepNyquistHz = 38.4e6;
}

MicronTransport::MicronTransport(QObject* parent)
    : anan::P2Transport(parent)
{
    m_usb = new MicronUsb(nullptr);
    // The reader thread posts; the slot runs where this object lives (the I/O
    // thread once Hl2Backend has moved it there).
    connect(m_usb, &MicronUsb::rx0Data, this, [this] { drainRx0(); }, Qt::QueuedConnection);
    connect(m_usb, &MicronUsb::rx1Captured, this, [this] { onRx1Captured(); },
            Qt::QueuedConnection);   // build 938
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
    freeRx1Fft();   // build 938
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
    m_sweepOn = false;   // build 934: a new session starts without the WB sweep
    m_wide = false;      // build 944
    m_rx1On = false;     // build 938: nor the RX1 one (MicronUsb::open resets RX1)
    m_usb->setBs0SkipOnChange(1);
    m_rx0Hz = params.rxFrequencyHz;
    m_usb->setBs0Alternate(0, 0, -1);   // build 945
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
    m_sweepOn = false;   // build 934
    m_rx1On = false;     // build 938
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
    if (m_rx1On && MicronUsb::monoMs() - m_rx1ArmMs > 500) {
        // Build 938: no capture in 500 ms (no echo of the frequency? RX1 not
        // running?) -- the part is taken again; the window counts it.
        ++m_rx1Timeouts;
        const qint64 now = MicronUsb::monoMs();
        if (now - m_rx1TimeoutLogMs >= 5000) {
            m_rx1TimeoutLogMs = now;
            qCWarning(lcHl2) << "Micron-TRX: WB RX1 - no capture in 500 ms at"
                             << (m_rx1Idx < m_rx1Parts.size() ? m_rx1Parts[m_rx1Idx].centerHz : 0)
                             << "Hz (the device's echo of the RX1 frequency / rate, RX1 packets?)";
        }
        rx1Arm();
    }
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
        if (m_sweepOn) {
            // Build 934: the WB sweep has the band scope; the panadapter
            // stands still meanwhile.
            sweepFrame(f.db, f.centerHz, f.rate, f.timeMs);
            continue;
        }
        if (m_wide) {
            // Build 944: a half of the 3072 kHz panorama -- only a frame of
            // the half asked for (MicronUsb marks every frame with the
            // settings the device reported); then the other half.
            // Build 945: MicronUsb alternates the halves itself (the next
            // one sent at every frame's PN 0, the FPGA's rule) and marks each
            // frame with the half it was captured on -- no frame dropped.
            constexpr int kN = MicronUsb::BS0_BINS;
            constexpr int kKeep = kN - MicronUsb::PAN_WIDE_CUT_BINS;   // build 946: the inner edge cut
            if (f.rate != MicronUsb::PAN_WIDE_RATE - 1 || f.mirrored || f.half)
                continue;
            int half = -1;
            if (f.centerHz == wideHalfCentre(0))
                half = 0;
            else if (f.centerHz == wideHalfCentre(1))
                half = 1;
            if (half < 0)
                continue;
            if (m_wideDb.size() != static_cast<std::size_t>(2 * kKeep))
                m_wideDb.assign(static_cast<std::size_t>(2 * kKeep), 0.0f);
            // Build 946: the lower half gives up its top bins, the upper its
            // bottom ones -- the joint is in the middle of both.
            if (half == 0)
                std::copy(f.db.begin(), f.db.begin() + kKeep, m_wideDb.begin());
            else
                std::copy(f.db.begin() + (kN - kKeep), f.db.end(), m_wideDb.begin() + kKeep);
            m_wideHave[half] = true;
            if (m_wideHave[0] && m_wideHave[1]) {
                m_wideHave[0] = m_wideHave[1] = false;
                emit micronScopeFrame(QList<float>(m_wideDb.begin(), m_wideDb.end()),
                                      static_cast<double>(m_wideCentre),
                                      static_cast<double>(MicronUsb::panSpanHz(MicronUsb::PAN_WIDE_RATE)),
                                      MicronUsb::PAN_WIDE_RATE);
            }
            continue;
        }
        emit micronScopeFrame(QList<float>(f.db.begin(), f.db.end()), centre, span, f.rate);
    }
}

void MicronTransport::setMicronSweep(bool on, double loHz, double hiHz, int periodCode,
                                     int skipFrames, int settleMs, int avgFrames, int cutPct)
{
    if (!micronMode())
        return;
    if (!on) {
        if (!m_sweepOn)
            return;
        m_sweepOn = false;
        m_sweepParts.clear();
        // The panadapter's band scope back, as it asked for it last.
        m_usb->setBs0SkipOnChange(1);
        m_usb->setBs0Period(2);
        m_wide = false;   // build 944: applyScope starts the panorama afresh
        applyScope();
        qCInfo(lcHl2) << "Micron-TRX: WB sweep off";
        return;
    }
    m_sweepLo = std::clamp(std::min(loHz, hiHz), 0.0, kSweepNyquistHz);
    m_sweepHi = std::clamp(std::max(loHz, hiHz), 0.0, kSweepNyquistHz);
    m_sweepCutPct = std::clamp(cutPct, 0, 40);
    if (!buildSweepParts())
        return;
    m_sweepPeriod = std::clamp(periodCode, 0, 2);
    m_sweepSkip = std::clamp(skipFrames, 0, 8);
    m_sweepSettleMs = std::clamp(settleMs, 0, 2000);
    m_sweepAvg = std::clamp(avgFrames, 1, 20);
    const bool wasOn = m_sweepOn;
    m_sweepOn = true;
    m_usb->setBs0SkipOnChange(m_sweepSkip);
    m_usb->setBs0Period(m_sweepPeriod);
    m_wide = false;                      // build 945: the panorama's alternation off
    m_usb->setBs0Alternate(0, 0, -1);
    m_sweepIdx = 0;
    sweepTune();
    // Build 936: a new pass (the statistics count from here).
    if (wasOn)
        ++m_sweepRestarts;
    else
        m_sweepRestarts = 0;
    m_sweepPassStartMs = MicronUsb::monoMs();
    m_sweepStale = m_sweepEarly = 0;
    if (!wasOn)
        qCInfo(lcHl2).noquote() << "Micron-TRX: WB sweep on," << m_sweepLo / 1e6 << "-" << m_sweepHi / 1e6 << "MHz,"
                                << m_sweepParts.size() << "parts, period" << MicronUsb::bs0PeriodMs(m_sweepPeriod)
                                << "ms, skip" << m_sweepSkip << ", settle" << m_sweepSettleMs
                                << "ms, frames" << m_sweepAvg;
}

bool MicronTransport::buildSweepParts()
{
    constexpr int kRate = MicronUsb::BS0_RATES - 1;   // 1536 kHz
    const double span = static_cast<double>(MicronUsb::bs0SpanHz(kRate));
    const double binw = span / MicronUsb::BS0_BINS;   // 375 Hz
    const double lo = m_sweepLo;
    const double hi = m_sweepHi;
    // The step between the centres: the part less the edge cut, on whole bins.
    double step = span * (1.0 - 2.0 * m_sweepCutPct / 100.0);
    step = std::max(binw, std::round(step / binw) * binw);
    if (!(hi > lo))
        return false;
    // Build 935 (operator, 30.11: "when the frame the panorama needs goes by,
    // draw it on the panorama and the waterfall; the tuning centre may need
    // to be synchronised"): the centres are counted from the panadapter's
    // band scope centre, so one part is centred on it and its frames hold
    // the whole band the panadapter asked for (sweepFrame passes them on).
    // Part k: the band [A + (k - 1/2) step, A + (k + 1/2) step] within
    // [lo, hi]; its centre A + k step, kept inside [span / 2, Nyquist -
    // span / 2] (no mirrored half below 0 Hz, nothing above the Nyquist
    // frequency) -- a part at an end still holds its band, which is never
    // wider than the step.
    const double anchor = m_scopeHz > 0 ? static_cast<double>(m_scopeHz) : lo + step / 2.0;
    const long long kMin = static_cast<long long>(std::floor((lo - anchor) / step - 0.5)) + 1;
    const long long kMax = static_cast<long long>(std::ceil((hi - anchor) / step + 0.5)) - 1;
    std::vector<SweepPart> parts;
    for (long long k = kMin; k <= kMax && parts.size() < 200; ++k) {
        const double nominal = anchor + static_cast<double>(k) * step;
        const double a = std::max(lo, nominal - step / 2.0);
        const double b = std::min(hi, nominal + step / 2.0);
        if (!(b > a))
            continue;
        const double c = std::clamp(nominal, span / 2.0, kSweepNyquistHz - span / 2.0);
        parts.push_back(SweepPart{a, b, static_cast<qint64>(std::llround(c))});
    }
    if (parts.empty())
        return false;
    m_sweepParts = std::move(parts);
    m_sweepAnchorHz = m_scopeHz;
    return true;
}

void MicronTransport::sweepTune()
{
    if (m_sweepParts.empty())
        return;
    if (m_sweepIdx >= m_sweepParts.size())
        m_sweepIdx = 0;
    // One part alone: the band scope stays (change-gated in MicronUsb) and
    // its frames go on coming.
    m_usb->setBs0(m_sweepParts[m_sweepIdx].centerHz, MicronUsb::BS0_RATES - 1);
    m_sweepTunedMs = MicronUsb::monoMs();
    m_sweepGot = 0;
    m_sweepAcc.assign(static_cast<std::size_t>(MicronUsb::BS0_BINS), 0.0);
}

void MicronTransport::sweepFollowScope()
{
    if (!m_sweepOn || m_scopeHz == m_sweepAnchorHz)
        return;
    if (buildSweepParts()) {
        m_sweepIdx = 0;
        sweepTune();
        ++m_sweepRestarts;   // build 936
        m_sweepPassStartMs = MicronUsb::monoMs();
        qCInfo(lcHl2) << "Micron-TRX: WB sweep started again from the panadapter's centre" << m_scopeHz
                      << "Hz," << m_sweepParts.size() << "parts";
    }
}

void MicronTransport::setMicronSweepPanFeed(bool on)
{
    m_sweepFeedPan = on;
}

void MicronTransport::sweepFrame(const std::vector<float>& db, qint64 centerHz, int rate, qint64 timeMs)
{
    constexpr int kRate = MicronUsb::BS0_RATES - 1;
    constexpr int n = MicronUsb::BS0_BINS;
    if (m_sweepParts.empty() || m_sweepIdx >= m_sweepParts.size())
        return;
    const SweepPart& part = m_sweepParts[m_sweepIdx];
    // Only frames of this part's settings (MicronUsb marks every frame with
    // the settings the device reported), and not sooner than the settle time.
    if (rate != kRate || centerHz != part.centerHz || db.size() != static_cast<std::size_t>(n)) {
        ++m_sweepStale;   // build 936
        return;
    }
    if (timeMs - m_sweepTunedMs < m_sweepSettleMs) {
        ++m_sweepEarly;   // build 936
        return;
    }
    {
        // Build 935: a frame that holds the whole band the panadapter's band
        // scope would give (its centre / rate as last asked for) goes to the
        // panadapter and the waterfall too -- once a sweep, slowly, but live.
        const double span = static_cast<double>(MicronUsb::bs0SpanHz(kRate));
        const double want = static_cast<double>(MicronUsb::bs0SpanHz(m_scopeRate));
        const double wLo = std::max(0.0, static_cast<double>(m_scopeHz) - want / 2.0);
        const double wHi = std::min(kSweepNyquistHz, static_cast<double>(m_scopeHz) + want / 2.0);
        const double c = static_cast<double>(centerHz);
        if (m_sweepFeedPan && m_scopeHz > 0 && c - span / 2.0 <= wLo + 1.0 && c + span / 2.0 >= wHi - 1.0)
            emit micronScopeFrame(QList<float>(db.begin(), db.end()), c, span, rate);
    }
    if (m_sweepAcc.size() != static_cast<std::size_t>(n))
        m_sweepAcc.assign(static_cast<std::size_t>(n), 0.0);
    for (int j = 0; j < n; ++j)
        m_sweepAcc[static_cast<std::size_t>(j)] += std::pow(10.0, 0.1 * static_cast<double>(db[static_cast<std::size_t>(j)]));
    if (++m_sweepGot < m_sweepAvg)
        return;
    // The part's useful bins, true dBFS (protocol 3.2: + 3 * rate).
    const double span = static_cast<double>(MicronUsb::bs0SpanHz(kRate));
    const double binw = span / n;
    const double c = static_cast<double>(part.centerHz);
    int j0 = static_cast<int>(std::ceil((part.lo - c) / binw - 1e-9)) + n / 2;
    int j1 = static_cast<int>(std::ceil((part.hi - c) / binw - 1e-9)) + n / 2 - 1;
    j0 = std::clamp(j0, 0, n - 1);
    j1 = std::clamp(j1, j0, n - 1);
    const double honest = static_cast<double>(MicronUsb::bs0HonestOffsetDb(kRate));
    QList<float> out;
    out.reserve(j1 - j0 + 1);
    for (int j = j0; j <= j1; ++j)
        out.append(static_cast<float>(10.0 * std::log10(m_sweepAcc[static_cast<std::size_t>(j)] / m_sweepGot + 1e-30)
                                      + honest));
    const double firstHz = c + (j0 - n / 2) * binw;
    ++m_sweepIdx;
    const bool sweepEnd = m_sweepIdx >= m_sweepParts.size();
    if (sweepEnd)
        m_sweepIdx = 0;
    sweepTune();   // the next part first: the device retunes while the window draws
    emit micronWbSegment(out, firstHz, binw, sweepEnd);
    if (sweepEnd) {
        // Build 936: how the pass went (the window shows it; the log every 10 s).
        const qint64 now = MicronUsb::monoMs();
        const int ms = static_cast<int>(now - m_sweepPassStartMs);
        const int parts = static_cast<int>(m_sweepParts.size());
        emit micronWbSweepStats(parts, ms, m_sweepStale, m_sweepEarly, m_sweepRestarts);
        if (now - m_sweepStatsLogMs >= 10000) {
            m_sweepStatsLogMs = now;
            qCInfo(lcHl2) << "Micron-TRX: WB sweep pass," << parts << "parts in" << ms << "ms ("
                          << (parts > 0 ? ms / parts : 0) << "ms per part ), frames left out:"
                          << m_sweepStale << "of other settings," << m_sweepEarly
                          << "too early; started again" << m_sweepRestarts << "times";
        }
        m_sweepPassStartMs = now;
        m_sweepStale = m_sweepEarly = m_sweepRestarts = 0;
    }
}

void MicronTransport::setMicronWbRx1(bool on, double loHz, double hiHz, int rate, int fftSize,
                                     int settle, int avg, int cutPct, int usbXfer, int flags)
{
    if (!micronMode())
        return;
    if (!on) {
        if (!m_rx1On)
            return;
        m_rx1On = false;
        m_rx1Parts.clear();
        m_usb->disarmRx1Capture();     // build 943: its buffers freed there
        m_usb->setRx1(false, m_rx1Rate);   // SCP: RX1 disabled, its packets stop
        m_usb->setUsbTransfer(1024);   // MicronSDR's, for RX0 alone
        // Build 943 (operator, 1.12: "after the WB window closes, switch the
        // receiver off and free the resources"): the FFT plan and buffers and
        // the capture / power vectors are given back, not kept for the next
        // opening.
        freeRx1Fft();
        std::vector<SweepPart>().swap(m_rx1Parts);
        std::vector<float>().swap(m_rx1I);
        std::vector<float>().swap(m_rx1Q);
        std::vector<double>().swap(m_rx1Win);
        std::vector<double>().swap(m_rx1Pow);
        qCInfo(lcHl2) << "Micron-TRX: WB RX1 off, its resources freed";
        return;
    }
    m_rx1Rate = std::clamp(rate, 0, MicronUsb::BS0_RATES - 1);
    // Build 940: any size on 64-sample steps (the window follows the zoom
    // smoothly), not only powers of two.
    m_rx1Fft = std::clamp((fftSize + 32) / 64 * 64, 256, 65536);
    m_rx1Settle = std::clamp(settle, 0, 1 << 20);
    m_rx1Avg = std::clamp(avg, 1, 64);
    m_rx1WaitEcho = (flags & 1) != 0;
    m_rx1Invert = (flags & 2) != 0;
    // The parts: as the band scope sweep (build 934), at RX1's width, the
    // centres on whole FFT bins from lo (the main receiver is not followed).
    const double span = static_cast<double>(MicronUsb::bs0SpanHz(m_rx1Rate));
    const double binw = span / m_rx1Fft;
    const double lo = std::clamp(std::min(loHz, hiHz), 0.0, kSweepNyquistHz);
    const double hi = std::clamp(std::max(loHz, hiHz), 0.0, kSweepNyquistHz);
    double step = span * (1.0 - 2.0 * std::clamp(cutPct, 0, 40) / 100.0);
    step = std::max(binw, std::round(step / binw) * binw);
    if (!(hi > lo))
        return;
    std::vector<SweepPart> parts;
    for (double a = lo; a < hi && parts.size() < 2000;) {
        const double b = std::min(a + step, hi);
        double c = std::clamp((a + b) / 2.0, span / 2.0, kSweepNyquistHz - span / 2.0);
        c = std::round(c / binw) * binw;
        parts.push_back(SweepPart{a, b, static_cast<qint64>(std::llround(c))});
        a = b;
    }
    if (parts.empty())
        return;
    // The FFT: planned once per size (FFTW's planner under the process lock).
    if (m_fftN != m_rx1Fft) {
        freeRx1Fft();
        auto lock = WdspChannel::fftwSetupLock();
        m_fftIn = fftw_malloc(sizeof(fftw_complex) * static_cast<std::size_t>(m_rx1Fft));
        m_fftOut = fftw_malloc(sizeof(fftw_complex) * static_cast<std::size_t>(m_rx1Fft));
        m_fftPlan = fftw_plan_dft_1d(m_rx1Fft, static_cast<fftw_complex*>(m_fftIn),
                                     static_cast<fftw_complex*>(m_fftOut), FFTW_FORWARD, FFTW_ESTIMATE);
        m_fftN = m_rx1Fft;
        // Blackman-Harris, 4 terms (as the band scope's FFT).
        m_rx1Win.resize(static_cast<std::size_t>(m_rx1Fft));
        constexpr double kPi = 3.14159265358979323846;
        for (int k = 0; k < m_rx1Fft; ++k) {
            const double x = 2.0 * kPi * k / m_rx1Fft;
            m_rx1Win[static_cast<std::size_t>(k)] =
                0.35875 - 0.48829 * std::cos(x) + 0.14128 * std::cos(2 * x) - 0.01168 * std::cos(3 * x);
        }
    }
    m_rx1Parts = std::move(parts);
    const bool wasOn = m_rx1On;
    m_rx1On = true;
    m_usb->setUsbTransfer(usbXfer);
    m_usb->setRx1(true, m_rx1Rate);
    m_rx1Idx = 0;
    m_rx1PassStartMs = MicronUsb::monoMs();
    m_rx1LostAtPass = m_usb->rx1SeqLostTotal();
    m_rx1Timeouts = 0;
    rx1Arm();
    if (!wasOn)
        qCInfo(lcHl2).noquote() << "Micron-TRX: WB RX1 on," << lo / 1e6 << "-" << hi / 1e6 << "MHz,"
                                << m_rx1Parts.size() << "parts of" << span / 1000 << "kHz, FFT" << m_rx1Fft
                                << "x" << m_rx1Avg << ", settle" << m_rx1Settle << "samples, USB" << usbXfer
                                << "bytes, echo" << m_rx1WaitEcho << ", reversed" << m_rx1Invert;
}

void MicronTransport::rx1Arm()
{
    if (!m_rx1On || m_rx1Parts.empty())
        return;
    if (m_rx1Idx >= m_rx1Parts.size())
        m_rx1Idx = 0;
    const qint64 c = m_rx1Parts[m_rx1Idx].centerHz;
    m_usb->setRx1Freq(c);
    m_usb->armRx1Capture(c, m_rx1Rate, m_rx1Settle, m_rx1Fft * m_rx1Avg, m_rx1WaitEcho);
    m_rx1ArmMs = MicronUsb::monoMs();
}

void MicronTransport::onRx1Captured()
{
    qint64 freq = 0;
    if (!m_rx1On || !m_usb->takeRx1Capture(m_rx1I, m_rx1Q, &freq))
        return;
    if (m_rx1Idx >= m_rx1Parts.size() || freq != m_rx1Parts[m_rx1Idx].centerHz || !m_fftPlan)
        return;
    const SweepPart part = m_rx1Parts[m_rx1Idx];
    // The next part first: the device retunes while this one is computed.
    ++m_rx1Idx;
    const bool sweepEnd = m_rx1Idx >= m_rx1Parts.size();
    if (sweepEnd)
        m_rx1Idx = 0;
    rx1Arm();

    const int n = m_fftN;
    const std::size_t have = std::min(m_rx1I.size(), m_rx1Q.size());
    const int blocks = static_cast<int>(have / static_cast<std::size_t>(n));
    if (blocks < 1)
        return;
    m_rx1Pow.assign(static_cast<std::size_t>(n), 0.0);
    auto* in = static_cast<fftw_complex*>(m_fftIn);
    const auto* out = static_cast<const fftw_complex*>(m_fftOut);
    double wsum = 0.0;
    for (double w : m_rx1Win)
        wsum += w;
    for (int b = 0; b < blocks; ++b) {
        const std::size_t o = static_cast<std::size_t>(b) * static_cast<std::size_t>(n);
        for (int k = 0; k < n; ++k) {
            const double w = m_rx1Win[static_cast<std::size_t>(k)];
            in[k][0] = m_rx1I[o + static_cast<std::size_t>(k)] * w;
            in[k][1] = m_rx1Q[o + static_cast<std::size_t>(k)] * w;
        }
        fftw_execute(static_cast<fftw_plan>(m_fftPlan));
        // Bin j of the part (0 = lowest frequency): FFT bin j - n/2 (mod n).
        for (int j = 0; j < n; ++j) {
            const int f = (j + n / 2) % n;   // build 940: n need not be a power of two
            const double re = out[f][0], im = out[f][1];
            m_rx1Pow[static_cast<std::size_t>(j)] += re * re + im * im;
        }
    }
    if (m_rx1Invert)
        std::reverse(m_rx1Pow.begin(), m_rx1Pow.end());
    // dBFS per bin: a full-scale tone (|I + jQ| = 1) reads 0 dB.
    const double norm = 1.0 / (static_cast<double>(blocks) * wsum * wsum);
    const double span = static_cast<double>(MicronUsb::bs0SpanHz(m_rx1Rate));
    const double binw = span / n;
    const double c = static_cast<double>(part.centerHz);
    int j0 = static_cast<int>(std::ceil((part.lo - c) / binw - 1e-9)) + n / 2;
    int j1 = static_cast<int>(std::ceil((part.hi - c) / binw - 1e-9)) + n / 2 - 1;
    j0 = std::clamp(j0, 0, n - 1);
    j1 = std::clamp(j1, j0, n - 1);
    QList<float> outDb;
    outDb.reserve(j1 - j0 + 1);
    for (int j = j0; j <= j1; ++j)
        outDb.append(static_cast<float>(10.0 * std::log10(m_rx1Pow[static_cast<std::size_t>(j)] * norm + 1e-30)));
    emit micronWbSegment(outDb, c + (j0 - n / 2) * binw, binw, sweepEnd);
    if (sweepEnd) {
        const qint64 now = MicronUsb::monoMs();
        const quint64 lost = m_usb->rx1SeqLostTotal();
        const int parts = static_cast<int>(m_rx1Parts.size());
        emit micronWbRx1Stats(parts, static_cast<int>(now - m_rx1PassStartMs),
                              static_cast<int>(lost - m_rx1LostAtPass), m_rx1Timeouts);
        if (now - m_sweepStatsLogMs >= 10000) {
            m_sweepStatsLogMs = now;
            qCInfo(lcHl2) << "Micron-TRX: WB RX1 pass," << parts << "parts in" << now - m_rx1PassStartMs
                          << "ms, RX1 packets lost" << lost - m_rx1LostAtPass << ", parts taken again"
                          << m_rx1Timeouts;
        }
        m_rx1PassStartMs = now;
        m_rx1LostAtPass = lost;
        m_rx1Timeouts = 0;
    }
}

void MicronTransport::freeRx1Fft()
{
    if (!m_fftPlan && !m_fftIn && !m_fftOut)
        return;
    auto lock = WdspChannel::fftwSetupLock();
    if (m_fftPlan)
        fftw_destroy_plan(static_cast<fftw_plan>(m_fftPlan));
    if (m_fftIn)
        fftw_free(m_fftIn);
    if (m_fftOut)
        fftw_free(m_fftOut);
    m_fftPlan = m_fftIn = m_fftOut = nullptr;
    m_fftN = 0;
}

void MicronTransport::setWbBypass(int adcMask)
{
    if (!micronMode()) {
        anan::P2Transport::setWbBypass(adcMask);
        return;
    }
    m_usb->setBpfBypass(adcMask != 0);
}

void MicronTransport::setWideband(int adcMask, int updateMs)
{
    if (!micronMode())
        anan::P2Transport::setWideband(adcMask, updateMs);
    // Micron: no wideband stream (the WB window sweeps, setMicronSweep).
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
    if (!micronMode() || rate < 0 || rate >= MicronUsb::PAN_RATES)   // build 944: 6 = 3072 kHz
        return;
    m_scopeHz = centerHz;
    m_scopeRate = rate;
    if (m_sweepOn) {
        // Build 934: kept for the end of the WB sweep; build 935: the parts
        // follow a new centre (one of them centred on it).
        sweepFollowScope();
        return;
    }
    applyScope();   // build 944 (change-gated in MicronUsb)
}

void MicronTransport::applyScope()
{
    if (m_scopeRate == MicronUsb::PAN_WIDE_RATE) {
        // Build 944: the 3072 kHz panorama -- its halves at positive
        // frequencies (the centre at least 1536 kHz).
        const qint64 c = std::max<qint64>(static_cast<qint64>(m_scopeHz),
                                          MicronUsb::bs0SpanHz(MicronUsb::PAN_WIDE_RATE - 1));
        if (!m_wide || c != m_wideCentre) {
            m_wide = true;
            m_wideCentre = c;
            m_wideHave[0] = m_wideHave[1] = false;
        }
        // Build 945: the halves alternated by MicronUsb at each frame's PN 0.
        m_usb->setBs0Alternate(wideHalfCentre(0), wideHalfCentre(1), MicronUsb::PAN_WIDE_RATE - 1);
        return;
    }
    m_wide = false;
    m_usb->setBs0Alternate(0, 0, -1);   // build 945: the alternation off
    m_usb->setBs0(static_cast<qint64>(m_scopeHz), m_scopeRate);
}

qint64 MicronTransport::wideHalfCentre(int half) const
{
    // Build 946: (2048 - 267) bins of 375 Hz from the centre (667.875 kHz),
    // so each half reaches 100 kHz past the joint and gives that up.
    const qint64 binHz = MicronUsb::bs0SpanHz(MicronUsb::PAN_WIDE_RATE - 1) / MicronUsb::BS0_BINS;
    const qint64 q = static_cast<qint64>(MicronUsb::BS0_BINS / 2 - MicronUsb::PAN_WIDE_CUT_BINS) * binHz;
    return m_wideCentre + (half == 0 ? -q : q);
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
    if (m_sweepOn) {
        sweepFollowScope();   // build 934 / 935, as setMicronScope
        return;
    }
    applyScope();   // build 944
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
