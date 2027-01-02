#include "core/backends/hl2/Hl2Backend.h"

#include "aether/DrmEngine.h"
#include "core/AppActivity.h"
#include "core/backends/WdspNoiseBlanker.h"
#include "core/backends/hl2/Hl2Bands.h"
#include "core/backends/hl2/Hl2ModeVocabulary.h"

#include <QJsonArray>
#include <QJsonDocument>   // build 1004
#include <QJsonObject>

#include <chrono>
#include <cmath>
#include <cstring>   // build 1243: std::memcpy
#include <limits>

#include "core/backends/hl2/Hl2RxDsp.h"
#include "core/backends/hl2/Hl2AudioMixer.h"
#include "core/dsp/WdspProcessTally.h"
#include "core/dsp/WdspTxaGuard.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "core/backends/hl2/Hl2AdcPairing.h"
#include "core/backends/hl2/Hl2BandMemoryPolicy.h"
#include "core/backends/hl2/Hl2BandscopeHeadroom.h"
#include "core/backends/hl2/Hl2OverloadPolicy.h"
#include "core/backends/hl2/Hl2DspSetupPolicy.h"
#include "core/backends/hl2/Hl2GainSplit.h"
#include "core/backends/hl2/Hl2TxLevelPolicy.h"
#include "core/backends/hl2/MetisClient.h"
#include "core/backends/hl2/MetisProtocol.h"
#include "core/backends/anan/AnanDiversity.h"   // build 1184
#include "core/backends/anan/AnanForcedModel.h"
#include "core/backends/anan/P2Transport.h"
#include "core/backends/anan/AnanCodecFeed.h"
#include "core/backends/anan/AnanPureSignal.h"
#include "core/backends/anan/AnanTxEngine.h"
#include "core/backends/anan/AnanUiState.h"
#include "core/backends/anan/AnanXvtr.h"
#include "core/backends/anan/AnanFmState.h"   // build 1230
#include "core/backends/anan/AnanFreqCalMeasure.h"
#include "core/backends/micron/MicronTransport.h"   // MicronSDR branch, build 921
#include "core/backends/micron/MicronUsb.h"         // build 925: the band scope rates
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>

#include "core/AutomationBridgeSettings.h"
#include "core/AppSettings.h"
#include "core/LogManager.h"
#include <QFile>
#include <QFileInfo>
#include <QDateTime>
#include "core/RadioSettingsScope.h"
#include "core/backends/hl2/Hl2FreqCal.h"
#include "core/backends/hl2/Hl2Settings.h"
#include "core/fdv/FdvEngine.h"
#include "core/fdv/FdvState.h"
#include "core/ftx/FtxState.h"
#include "core/RttyTx.h"   // build 1109
#include "core/ftx/FtxBridge.h"
#include "core/ClientComp.h"
#ifdef Q_OS_WIN
// Two kernel32 calls, declared here rather than pulling <windows.h> (its
// min/max and other macros) into this file. Types as in the SDK.
extern "C" __declspec(dllimport) void* __stdcall GetCurrentProcess();
extern "C" __declspec(dllimport) int __stdcall SetPriorityClass(void* hProcess,
                                                                unsigned long dwPriorityClass);
#endif

#include <QByteArray>
#include <QHostAddress>
#include <QLoggingCategory>
#include <QPointer>
#include <QThread>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>

// Hl2Backend.h seeds m_alcTargetPeak with a literal (it can only
// forward-declare Hl2TxDsp); this keeps the seed equal to the modulator's
// default so a pre-connect snapshot is honest.
static_assert(AetherSDR::hl2::Hl2TxDsp::Config{}.alcTargetPeak == 0.85,
              "Hl2Backend.h seeds m_alcTargetPeak with this value — keep them equal");

// lcHl2Tx moved to LogManager.h/.cpp beside every other category: this string
// has a second writer now (MetisClient's host-queue starvation lines), and one
// shared object is better than two with separate enabled flags.

namespace AetherSDR::hl2 {

// ANAN fork build 468 (operator, 16.11: "do not look at the network limits,
// let the user think about it"): the ANAN boards are gigabit and send each DDC
// in its own UDP stream, so the HL2's 100BASE-T EP6 budget (maxReceiversAtRate)
// no longer limits receivers or spans; the board's DDC count does.
constexpr int ananReceiversAtRate(int /*sampleRateHz*/, int hardMax) noexcept
{
    return hardMax < 1 ? 1 : hardMax;
}

// Declared incomplete in the header so it keeps its forward declarations of
// MetisClient/Hl2RxDsp/Hl2TxDsp; the async connect is the only thing that needs
// their Config types by value. See beginDspSetup().
struct Hl2Backend::PendingConnect {
    MetisClient::Params mp;
    Hl2RxDsp::Config dc;
    Hl2TxDsp::Config tc;
    int actualNumRx = 0;
    // Which connect this is. A disconnect, or a second connect, bumps
    // m_connectGeneration; a build whose generation is stale on completion
    // tears itself down instead of starting a wire nobody asked for.
    quint64 generation = 0;
    // How long this phase has been running. Belongs to the connect rather than
    // to the backend so a superseded build cannot report the new one's elapsed.
    QElapsedTimer clock;
    // Set when the phase watchdog has already released the caller with a
    // dspSetupFinished(). The build is still running and finishDspSetup() will
    // reach its stale branch later; this stops that branch emitting a second
    // end-of-phase edge for one connect.
    bool finishSignalled = false;
};

// What the I/O thread carries back. Parallel arrays indexed by DDC rather than
// a vector of structs so a partial build — the trim-on-failure case — reads the
// same way as a complete one.
struct Hl2Backend::DspSetupResult {
    std::vector<bool> rxOk;
    std::vector<int> rxChannelId;
    std::vector<std::string> rxErr;
    bool txOk = false;
    std::string txErr;
};

namespace {

// ANAN fork build 954: the view centre nearest wantHz that keeps the filter
// [loHz, hiHz] (RF) within +-triggerHz of it -- inside the screen short of the
// edge bounce; a filter wider than that is centred.
double filterFitCenterHz(double wantHz, double loHz, double hiHz, double triggerHz)
{
    const double minC = hiHz - triggerHz;
    const double maxC = loHz + triggerHz;
    if (!(minC <= maxC))
        return (loHz + hiHz) / 2.0;
    return std::clamp(wantHz, minC, maxC);
}

SampleRate sampleRateEnum(int hz) noexcept
{
    switch (hz) {
    case 96000:  return SampleRate::R96k;
    case 192000: return SampleRate::R192k;
    case 384000: return SampleRate::R384k;
    case 768000: return SampleRate::R768k;      // ANAN (Protocol 2) only
    case 1536000: return SampleRate::R1536k;    // ANAN (Protocol 2) only
    default:     return SampleRate::R48k;
    }
}

// kIqSampleRatesHz has moved to Hl2Backend.h — still ONE list, now visible to
// the capability test so the declaration is pinned against the array production
// reads rather than against a copy. See the comment there.

// The radio's rated output, in watts, as the gauges' full-scale reference.
//
// The HL2 wiki's own FAQ: "The Hermes-Lite 2.0 is a QRP transceiver and
// achieves 5W out on all HF amateur radio bands." A published figure rather
// than a measurement, which is the right kind of number for a scale — it must
// be the same on every operator's radio, not a property of one unit's PA.
constexpr int kHl2RatedOutputWatts = 5;

// The widest rate this session will offer. "Use low bandwidth mode" caps it at
// 96 kHz (6.3 Mbps) instead of 384 kHz (25.2 Mbps, 3048 packets/s), for
// requests and advertised limits alike.
int maxIqSampleRateHz() noexcept
{
    constexpr int kLowBandwidthCeilingHz = 96000;
    if (!Hl2Settings::lowBandwidth())
        return kIqSampleRatesHz[std::size(kIqSampleRatesHz) - 1];
    return kLowBandwidthCeilingHz;
}

// Snap a requested span (Hz) to the nearest offered rate in the log domain:
// the rates are octave-spaced and zoom is multiplicative, so linear-nearest
// would bias toward the wider neighbour.
int nearestIqSampleRateHz(double requestedHz) noexcept
{
    // Below the narrowest rate there is nothing to interpolate toward, and log()
    // of a non-positive request is undefined.
    if (!(requestedHz > 0.0))
        return kIqSampleRatesHz[0];

    const int ceiling = maxIqSampleRateHz();
    int best = kIqSampleRatesHz[0];
    double bestDistance = std::numeric_limits<double>::infinity();
    for (const int rate : kIqSampleRatesHz) {
        if (rate > ceiling)
            break;                     // ascending list; nothing wider is offered
        const double distance =
            std::abs(std::log(requestedHz / static_cast<double>(rate)));
        if (distance < bestDistance) {
            bestDistance = distance;
            best = rate;
        }
    }
    return best;
}

// Neutral AGC vocabulary -> WDSP RXA AGC mode. WDSP also has "long" (1), which
// the slice model's four-way control never produces, so it is unreachable here
// rather than silently aliased onto something else.
//
// A free function because two callers need it: the operator's AGC change, and the
// rebuild a sample-rate change forces (a reconfigured channel opens on WDSP's own
// defaults, so the current mode has to be reapplied or the operator's AGC would
// silently revert every time they zoomed).
int wdspAgcMode(const QString& mode) noexcept
{
    const QString m = mode.trimmed().toLower();
    if (m == QLatin1String("off"))   return 0;
    if (m == QLatin1String("slow"))  return 2;
    if (m == QLatin1String("fast"))  return 4;
    return 3;                                  // medium: WDSP's own default
}

WdspChannel::Mode modeFromString(const QString& mode) noexcept
{
    const QString u = mode.toUpper();
    if (u == QLatin1String("LSB"))  return WdspChannel::Mode::Lsb;
    if (u == QLatin1String("USB"))  return WdspChannel::Mode::Usb;
    if (u == QLatin1String("DSB"))  return WdspChannel::Mode::Dsb;
    if (u == QLatin1String("CWL"))  return WdspChannel::Mode::Cwl;
    // "CW" is the upper-sideband CW mode name the rest of the app uses (it is
    // what TciProtocol::tciToSmartSDR produces for TCI's `cw`, and what a Flex
    // reports); "CWU" is the explicit spelling. Only CWU was listed, so plain CW
    // fell through to the USB fallback below and was demodulated as SSB -- the
    // mode indicator read CW while the passband and detector were not.
    if (u == QLatin1String("CWU") || u == QLatin1String("CW"))
        return WdspChannel::Mode::Cwu;
    if (u == QLatin1String("FM") || u == QLatin1String("NFM"))
        return WdspChannel::Mode::Fm;
    if (u == QLatin1String("AM"))   return WdspChannel::Mode::Am;
    if (u == QLatin1String("DIGU")) return WdspChannel::Mode::Digu;
    if (u == QLatin1String("DIGL")) return WdspChannel::Mode::Digl;
    // ANAN fork build 1104: RTTY as a Flex radio has it -- the slice
    // frequency is the mark; an upper-sideband detector with its zero
    // kRttyMarkAudioHz below the mark (cwBfoOffsetHz) puts the mark at that
    // audio pitch and the space (shift below the mark) under it, where the
    // RTTY decoder looks for them.
    if (u == QLatin1String("RTTY")) return WdspChannel::Mode::Digu;
    if (u == QLatin1String("SAM"))  return WdspChannel::Mode::Sam;
    if (u == QLatin1String("DRM"))  return WdspChannel::Mode::Drm;
    if (u == QLatin1String("WBFM") || u == QLatin1String("WFM")) return WdspChannel::Mode::Wbfm;
    return WdspChannel::Mode::Usb;
}

// The data modes WSJT-X and similar decoders select.
bool isDigitalDataMode(const QString& mode) noexcept
{
    return mode.compare(QLatin1String("DIGU"), Qt::CaseInsensitive) == 0
           || mode.compare(QLatin1String("DIGL"), Qt::CaseInsensitive) == 0
           || mode.compare(QLatin1String("RTTY"), Qt::CaseInsensitive) == 0;   // build 1104
}

// wdspAgcMode() falls back to medium for unknown strings, so the restore
// boundary drops unknown values instead of persisting a silent "med". Uses
// SliceModel's four-way vocabulary ("med", not "medium").
bool isKnownAgcModeString(const QString& mode) noexcept
{
    const QString m = mode.trimmed().toLower();
    return m == QLatin1String("off") || m == QLatin1String("slow")
           || m == QLatin1String("med") || m == QLatin1String("fast");
}

// ANAN fork, build 549 (operator, 20.11: "AGC is forbidden in DIGI -- allow
// it, on by default; it is remembered for the DIGI mode group"). The AGC mode
// DIGU / DIGL run, in AppSettings "AnanAgcModeDigi"; never set -- medium, the
// receiver's default.
QString digiAgcMode()
{
    const QString m = AppSettings::instance()
        .value(QStringLiteral("AnanAgcModeDigi"), QStringLiteral("med")).toString().trimmed().toLower();
    return isKnownAgcModeString(m) ? m : QStringLiteral("med");
}

void storeDigiAgcMode(const QString& mode)
{
    auto& st = AppSettings::instance();
    st.setValue(QStringLiteral("AnanAgcModeDigi"), mode);
    st.save();
}

// The receiver the FTX mode has taken over keeps AGC off, as before: its
// decoders take the I/Q and it is out of the loudspeaker.
bool isFtxDdc(int ftxSliceDdc, int ddc) noexcept
{
    return ftxSliceDdc >= 0 && ftxSliceDdc == ddc;
}

// Default RX passband per mode, in Hz relative to the carrier; the sign carries
// the sideband (SliceModel's convention), and a wrong sign would be silently
// "corrected" by normalizeFilterPolarity. Digital modes pass the full 3 kHz
// window WSJT-X expects.
std::pair<int, int> defaultPassbandForMode(const QString& mode) noexcept
{
    const QString u = mode.toUpper();
    if (u == QLatin1String("USB"))  return {100, 2900};
    if (u == QLatin1String("LSB"))  return {-2900, -100};
    if (u == QLatin1String("DIGU")) return {150, 3000};
    if (u == QLatin1String("DIGL")) return {-3000, -150};
    // Build 1104: RTTY, mark-relative (the slice frequency is the mark): 500 Hz
    // around the middle of mark (0) and space (-170), as the RTTY filter
    // presets place it.
    if (u == QLatin1String("RTTY")) return {-335, 165};
    // CW: 500 Hz centred on the carrier; the pitch offset is in the BFO
    // (cwBfoHz), so CWU and CWL share this entry. Matches VfoWidget's
    // {-w/2, +w/2} presets and FlexLib Slice.cs (cuts clamped to
    // ±12000 - CWPitch).
    if (u == QLatin1String("CWU") || u == QLatin1String("CW")
        || u == QLatin1String("CWL")) return {-250, 250};
    // Carrier-straddling modes: symmetric about the carrier, which the envelope
    // and synchronous detectors both need.
    if (u == QLatin1String("AM") || u == QLatin1String("SAM")) return {-4000, 4000};
    if (u == QLatin1String("DSB")) return {-3000, 3000};
    if (u == QLatin1String("FM") || u == QLatin1String("NFM")) return {-8000, 8000};
    if (u == QLatin1String("WBFM") || u == QLatin1String("WFM")) return {-40000, 40000};
    if (u == QLatin1String("DRM")) return {-5000, 5000};
    return {150, 3000};   // matches modeFromString's USB fallback
}

// The tuning range capabilities() declares; a remembered frequency, pan centre
// or notch outside it is dropped.
constexpr double kTuningMinHz = 100'000.0;
constexpr double kTuningMaxHz = 38'400'000.0;

[[nodiscard]] bool restorableRfHz(double hz, double minHz = kTuningMinHz,
                                  double maxHz = kTuningMaxHz) noexcept
{
    // Build 317: or on a configured transverter's band.
    return (hz >= minHz && hz <= maxHz)
           || anan::AnanXvtrStore::instance().forRf(hz, minHz, maxHz) != nullptr;
}

// ANAN-100D port: 122.88 MSPS ADCs, receive coverage 10 kHz - 55 MHz.
constexpr double kAnanTuningMinHz = 10'000.0;
constexpr double kAnanTuningMaxHz = 55'000'000.0;

// A remembered passband is kept only as a sane pair inside the 12 kHz audio
// ceiling; a CW pair must also contain the carrier (pre-#4914 pairs do not).
[[nodiscard]] bool restorablePassband(double lowHz, double highHz, bool cw) noexcept
{
    return lowHz < highHz && lowHz >= -12'000.0 && highHz <= 12'000.0
        && (!cw || (lowHz < 0.0 && highHz > 0.0));
}

// The CW BFO offset for `mode`, in Hz of audio: where a signal on the marker
// should come out. Positive for upper-sideband CW, negative for lower, zero
// otherwise. WDSP's detector has no BFO (the NBP edges select the sideband),
// so the pitch comes from offsetting the detector's zero: dspFilterHz() maps
// carrier-relative cuts to audio and rxShiftHz() moves the zero.
// ANAN-100D port: after an unkey the receivers still hear our own
// transmitter for 178..285 ms (relay turnaround, the PA's tail, the TX
// attenuator released). Inside this window no S-meter reading and no
// panadapter frame is published, and the FFT history is dropped when it
// ends, so neither the needle nor the trace shows the transient.
constexpr qint64 kAnanUnkeyGuardMs = 350;

// Build 1104: the audio pitch of an RTTY mark (SliceModel's default
// rtty_mark; the RTTY decoder's "Auto" reads it from the slice).
constexpr int kRttyMarkAudioHz = 2125;

double cwBfoOffsetHz(const QString& mode, int pitchHz) noexcept
{
    const QString u = mode.toUpper();
    if (u == QLatin1String("RTTY"))   // build 1104: the mark at 2125 Hz of audio
        return static_cast<double>(kRttyMarkAudioHz);
    if (u == QLatin1String("CWU") || u == QLatin1String("CW"))
        return static_cast<double>(pitchHz);
    if (u == QLatin1String("CWL"))
        return -static_cast<double>(pitchHz);
    return 0.0;
}

// Default TX passband per mode, in Hz, positive for every mode. RX
// (RXANBPSetFreqs) selects the sideband by the passband's sign; Hl2TxDsp
// selects it by mode (isLowerSideband() negates Q) and treats the passband as
// an audio magnitude, so a negative pair flips LSB/DIGL onto USB
// (hl2_txdsp_test). WDSP TXA is signed like RXA, so read docs/HERMES.md
// section 5 before moving TX onto a TXA channel. QString adapter over
// hl2::defaultTxPassbandForModeName, which holds the mapping.
std::pair<int, int> defaultTxPassbandForMode(const QString& mode) noexcept
{
    const QByteArray utf8 = mode.toUtf8();
    return AetherSDR::hl2::defaultTxPassbandForModeName(
        std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())));
}

// Phase-1 data-plane payload: a raw little-endian float32 array. RadioModel's
// relay decodes it; the binary step-4 frame format supersedes this later.
QByteArray floatBytes(const std::vector<float>& v)
{
    return {reinterpret_cast<const char*>(v.data()),
            static_cast<qsizetype>(v.size() * sizeof(float))};
}

}  // namespace

std::span<const int> Hl2Backend::iqRates() const noexcept
{
    // MicronSDR branch, build 921: the Micron-TRX's receiver is 48 kHz only.
    if (m_micron.load(std::memory_order_relaxed))
        return std::span<const int>(kAnanIqSampleRatesHz, 1);
    // Protocol 1 firmware (build 194): the DDCs stop at 384 ksps.
    if (m_ananP1.load(std::memory_order_relaxed))
        return std::span<const int>(kAnanIqSampleRatesHz, 4);
    return std::span<const int>(kAnanIqSampleRatesHz);
}

int Hl2Backend::maxIqRateHz() const noexcept
{
    const auto rates = iqRates();
    return rates[rates.size() - 1];
}

int Hl2Backend::nearestIqRateHz(double requestedHz) const noexcept
{
    const auto rates = iqRates();
    if (!(requestedHz > 0.0))
        return rates.front();
    const int ceiling = maxIqRateHz();
    int best = rates.front();
    double bestDistance = std::numeric_limits<double>::infinity();
    for (const int rate : rates) {
        if (rate > ceiling)
            break;
        const double distance = std::abs(std::log(requestedHz / static_cast<double>(rate)));
        if (distance < bestDistance) {
            bestDistance = distance;
            best = rate;
        }
    }
    return best;
}

bool Hl2Backend::ananOnSixMeters() const noexcept
{
    // bandKeyForHz() files everything above 32 MHz as "8m": on the ANAN, 6 m.
    return m_currentBandKey == QLatin1String("8m") || m_currentBandKey == QLatin1String("6m");
}

double Hl2Backend::couplerWatts(int raw) const noexcept
{
    // Thetis console.cs computeAlexFwdPower, by model (anan::ModelTraits):
    // V = (raw - offset) / 4095 * Vref, W = V^2 / bridge. ANAN-100D: bridge
    // 0.095, 3.3 V, offset 6.
    // Uncorrected (operator, 31.10): the per-band Power Meter Calibration
    // applies to the displayed forward power only (ananFwdDisplayWatts), and
    // SWR is computed from these clean readings. (The single "AnanFwdPowerCal"
    // factor of 29.10 is gone.)
    return anan::couplerWatts(ananTraits().fwd, raw, ananOnSixMeters());
}

double Hl2Backend::couplerRevWatts(int raw) const noexcept
{
    // Thetis computeRefPower: its own constants per model (ANAN-100D: bridge
    // 0.095, 0.5 on 6 m, 3.3 V, offset 3), not the forward ones.
    return anan::couplerWatts(ananTraits().rev, raw, ananOnSixMeters());
}

// Build 267: "Forcedly assign the radio" (anan/AnanForcedModel.h). Kept per
// reported board id; a forced model must run over the session's protocol.
std::vector<anan::AnanModel> Hl2Backend::ananModelsForProtocol() const
{
    return anan::modelsForProtocol(m_ananP1.load(std::memory_order_relaxed));
}

bool Hl2Backend::ananForcedModel(anan::AnanModel* out) const
{
    const auto m = anan::forcedModelFor(m_ananBoardId, m_ananP1.load(std::memory_order_relaxed));
    if (m && out)
        *out = *m;
    return m.has_value();
}

void Hl2Backend::resolveAnanModel()
{
    // Without "Forcedly assign the radio" the model is the reported board's
    // (the combo is locked); with it, the operator's model.
    anan::AnanModel m = anan::defaultModelFor(m_ananBoardId);
    const bool forced = ananForcedModel(&m);
    if (m != m_ananModel || !m_ananModelLogged) {
        m_ananModelLogged = true;
        qCInfo(lcHl2) << "ANAN: board" << int(m_ananBoardId) << "->" << anan::modelTraits(m).key
                      << (forced ? "(forcedly assigned by the operator)" : "");
    }
    m_ananModel = m;
    anan::AnanUiState::instance().odyssey3 = m == anan::AnanModel::Odyssey3;   // build 855
    // Build 724: the Hermes-Lite 2's level references. Its LNA stands where
    // the ANAN's attenuator does (attenuation = 48 - gain): with the display
    // not following it, as on the ANAN, the trace and S-meter read the
    // antenna at the top gain and drop with the attenuation -- the floor the
    // AUTO loop holds. 0 dBFS = +3 dBm at 0 dB gain (Hl2DbReference), so
    // -45 dBm at +48 dB. The AGC ceiling: the law the HL2 was tuned on
    // (no extra; the ANAN needs +40 for its colder IQ).
    const bool hl2 = ananIsHl2();
    m_dbRef.setDefaultFullScaleDbm(hl2 ? Hl2DbReference::kFullScaleDbmAtZeroGain - anan::kHl2GainAtZeroAttDb
                                       : 10.0);
    m_dbRef.setExtraAgcCeilingDb(hl2 ? 0.0 : 40.0);
    anan::AnanUiState::instance().hermesLite = hl2;
}

void Hl2Backend::pushAnanForcedBoard()
{
    if (!m_metis)
        return;
    // Every reported board's assignment: the transport learns which board the
    // radio reports only when its session starts. Direct: it keeps them in
    // atomics, read when the session is configured.
    for (const std::uint8_t reported : {anan::kBoardIdHermes, anan::kBoardIdHermesII, anan::kBoardIdAngelia,
                                        anan::kBoardIdOrion, anan::kBoardIdOrion2, anan::kBoardIdSaturn,
                                        anan::kBoardIdSaturnMkII, anan::kBoardIdHermesC10}) {
        // The protocol check is the transport's (it knows the session's).
        const auto m = anan::forcedModelFor(reported, false);
        const int board = m ? int(anan::modelTraits(*m).boardId) : 0;
        QMetaObject::invokeMethod(m_metis, "setForcedBoardId", Qt::DirectConnection,
                                  Q_ARG(int, int(reported)), Q_ARG(int, board));
    }
}

// ---- ANAN fork build 726 (operator, 25.11: "look how Quisk does it and make
// the settings; the codec is an option, and we must assume every option is
// fitted on the radio") ----
//
// Quisk's Hermes-Lite 2 settings (quisk_conf_defaults.py, hermes/
// quisk_hardware.py), with its defaults, except where "every option fitted"
// decides: the AK4951 codec board and the N2ADR filter board present, the
// PA on. Bias adjustment and the EEPROM IP / MAC are not here (they write the
// board's EEPROM).
QVariantMap Hl2Backend::hl2Options()
{
    const auto& st = AppSettings::instance();
    auto b = [&st](const char* k, bool def) {
        return st.value(QLatin1String(k), def ? QStringLiteral("True") : QStringLiteral("False"))
                   .toString() == QLatin1String("True");
    };
    auto i = [&st](const char* k, int def) { return st.value(QLatin1String(k), def).toInt(); };
    return QVariantMap{
        {QStringLiteral("powerAmp"), b("Hl2PowerAmp", true)},
        {QStringLiteral("lowPwrTrDisable"), b("Hl2LowPwrTrDisable", false)},
        {QStringLiteral("txLatencyMs"), std::clamp(i("Hl2TxLatencyMs", 10), 0, 127)},
        {QStringLiteral("pttHangMs"), std::clamp(i("Hl2PttHangMs", 4), 0, 31)},
        {QStringLiteral("txLnaDb"), std::clamp(i("Hl2TxLnaDb", -12), -12, 48)},
        {QStringLiteral("disableSync"), b("Hl2DisableSync", false)},
        {QStringLiteral("disableWatchdog"), b("Hl2DisableWatchdog", false)},
        {QStringLiteral("resetOnDisconnect"), b("Hl2ResetOnDisconnect", false)},
        {QStringLiteral("iobRxIn"), std::clamp(i("Hl2IobRxIn", 0), 0, 2)},
        {QStringLiteral("pwmBandIndicator"), b("Hl2PwmBandIndicator", false)},
        {QStringLiteral("codec"), b("Hl2CodecAk4951", true)},
        {QStringLiteral("filterBoard"), b("Hl2FilterBoardN2adr", true)},
        {QStringLiteral("cl1"), b("Hl2Cl1", false)},
        {QStringLiteral("atuAh4"), b("Hl2AtuAh4", false)},
    };
}

void Hl2Backend::applyHl2Options(const QVariantMap& in)
{
    static const QHash<QString, QString> kKeys{
        {QStringLiteral("powerAmp"), QStringLiteral("Hl2PowerAmp")},
        {QStringLiteral("lowPwrTrDisable"), QStringLiteral("Hl2LowPwrTrDisable")},
        {QStringLiteral("txLatencyMs"), QStringLiteral("Hl2TxLatencyMs")},
        {QStringLiteral("pttHangMs"), QStringLiteral("Hl2PttHangMs")},
        {QStringLiteral("txLnaDb"), QStringLiteral("Hl2TxLnaDb")},
        {QStringLiteral("disableSync"), QStringLiteral("Hl2DisableSync")},
        {QStringLiteral("disableWatchdog"), QStringLiteral("Hl2DisableWatchdog")},
        {QStringLiteral("resetOnDisconnect"), QStringLiteral("Hl2ResetOnDisconnect")},
        {QStringLiteral("iobRxIn"), QStringLiteral("Hl2IobRxIn")},
        {QStringLiteral("pwmBandIndicator"), QStringLiteral("Hl2PwmBandIndicator")},
        {QStringLiteral("codec"), QStringLiteral("Hl2CodecAk4951")},
        {QStringLiteral("filterBoard"), QStringLiteral("Hl2FilterBoardN2adr")},
        {QStringLiteral("cl1"), QStringLiteral("Hl2Cl1")},
        {QStringLiteral("atuAh4"), QStringLiteral("Hl2AtuAh4")},
    };
    auto& st = AppSettings::instance();
    bool any = false;
    for (auto it = in.constBegin(); it != in.constEnd(); ++it) {
        const auto k = kKeys.constFind(it.key());
        if (k == kKeys.constEnd())
            continue;
        // The numbers; every other key is a switch (a combo's index 0 / 1 too).
        static const QSet<QString> kInts{QStringLiteral("txLatencyMs"), QStringLiteral("pttHangMs"),
                                         QStringLiteral("txLnaDb"), QStringLiteral("iobRxIn")};
        if (kInts.contains(it.key()))
            st.setValue(*k, it.value().toInt());
        else
            st.setValue(*k, it.value().toBool() ? QStringLiteral("True") : QStringLiteral("False"));
        any = true;
    }
    if (!any)
        return;
    st.save();
    if (ananIsHl2())
        pushHl2Options();
}

void Hl2Backend::pushHl2Options()
{
    const QVariantMap o = hl2Options();
    // The board options go through the machinery the HL2 had (dither bit,
    // codec gate, CL1, the AH-4 request, the filter board).
    Hl2HardwareOptions next = m_hw;
    next.codec = o.value(QStringLiteral("codec")).toBool() ? Hl2HardwareOptions::Codec::Ak4951
                                                           : Hl2HardwareOptions::Codec::None;
    // 0x00[11]: an AK4951 board's loudspeaker on; without one the PWM output
    // as band indicator (else fan speed) -- Quisk hermes_PWM.
    next.ditherBit = next.codec == Hl2HardwareOptions::Codec::Ak4951
                     || o.value(QStringLiteral("pwmBandIndicator")).toBool();
    next.randomBit = false;   // 0x00[12] is the supply sync here: setHl2Options
    next.filterBoard = o.value(QStringLiteral("filterBoard")).toBool()
                           ? Hl2HardwareOptions::FilterBoard::N2adrRxTx
                           : Hl2HardwareOptions::FilterBoard::None;
    next.cl1RefClock = o.value(QStringLiteral("cl1")).toBool();
    next.atuGateware = o.value(QStringLiteral("atuAh4")).toBool();
    applyHardwareOptions(next, /*persist=*/false);
    if (m_metis)
        QMetaObject::invokeMethod(m_metis, "setHl2Options", Qt::QueuedConnection, Q_ARG(QVariantMap, o));
    applyBandFilter("hl2 settings");
}

QVariantMap Hl2Backend::ananHwFields() const
{
    const auto& t = ananTraits();
    const bool forced = ananForcedModel();
    const std::uint8_t board = forced ? t.boardId : m_ananBoardId;
    const auto profile = anan::boardProfileFor(board).value_or(anan::defaultBoardProfile());
    // Build 267: locked to the reported model unless forcedly assigned; then
    // every model this protocol drives.
    QStringList models;
    if (forced) {
        for (const anan::AnanModel m : ananModelsForProtocol())
            models << QString::fromLatin1(anan::modelTraits(m).key);
    } else {
        models << QString::fromLatin1(t.key);
    }
    const auto& st = AppSettings::instance();
    auto on = [&st](const char* key, bool def) {
        return st.value(QLatin1String(key), def ? QStringLiteral("True") : QStringLiteral("False"))
                   .toString() == QLatin1String("True");
    };
    return QVariantMap{
        {QStringLiteral("ananBoardId"), int(m_ananBoardId)},
        {QStringLiteral("ananModel"), QString::fromLatin1(t.key)},
        {QStringLiteral("ananModels"), models},
        {QStringLiteral("ananOrionMic"), t.orionMic},
        {QStringLiteral("ananXlrMic"), t.xlrMic},
        {QStringLiteral("ananAdc2Bank"), profile.hasAdc1FilterBank},
        {QStringLiteral("ananNumAdcs"), profile.numAdcs},   // build 671
        // Build 213: over Protocol 1 all five boards have the Thetis PS pair.
        // Build 744: the Hermes-Lite 2 as well (deskHPSDR: DDC2 / DDC3).
        {QStringLiteral("ananPureSignal"), profile.psSupported || m_ananP1.load(std::memory_order_relaxed)},
        // Build 723: a Hermes-Lite 2 -- the page shows what applies to it.
        {QStringLiteral("ananHermesLite"), m_ananBoardId == anan::kBoardIdHermesLite},
        {QStringLiteral("ananMicPttOff"), on("AnanMicPttOff", false)},
        {QStringLiteral("ananMicTipPtt"), on("AnanMicTipPtt", false)},
        {QStringLiteral("ananMicBias"), on("AnanMicBias", false)},
        {QStringLiteral("ananMicXlr"), on("AnanMicXlr", false)},
        // Build 1208: "Disable audio amplifier" -- Protocol 2, the boards with
        // the amplifier control (ORION2 / SATURN), as Thetis offers it.
        {QStringLiteral("ananSpkAmpAvail"),
         profile.hasSpeakerAmpMute && !m_ananP1.load(std::memory_order_relaxed)},
        {QStringLiteral("ananSpkAmpOff"), on("AnanSpkAmpOff", false)},
        {QStringLiteral("ananAdc2GndOnTx"), on("AnanAdc2GndOnTx", true)},
        {QStringLiteral("ananAdc2FullAttOnTx"), on("AnanAdc2FullAttOnTx", true)},   // build 542
        {QStringLiteral("ananAdc1FullAttOnTx"), on("AnanAdc1FullAttOnTx", true)},   // build 561: RX1
        // Build 502: "Bypass BPF When TX", "PS Coupler Always when TX".
        {QStringLiteral("ananTxBypassBpf"), on("AnanTxBypassBpf", false)},
        {QStringLiteral("ananTxBypassBpf2"), on("AnanTxBypassBpf2", false)},   // build 506
        {QStringLiteral("ananPsCouplerOnTx"), on("AnanPsCouplerOnTx", false)},
        // Build 267 (replaces build 245's 7000-style filter option).
        {QStringLiteral("ananForceModel"), forced},
        {QStringLiteral("ananReportedModel"),
         QString::fromLatin1(anan::modelTraits(anan::defaultModelFor(m_ananBoardId)).key)},
    };
}

void Hl2Backend::applyAnanHwFields(const QVariantMap& in)
{
    auto& st = AppSettings::instance();
    bool any = false;
    for (const char* k : {"AnanMicPttOff", "AnanMicTipPtt", "AnanMicBias", "AnanMicXlr",
                          "AnanSpkAmpOff",   // build 1208
                          "AnanAdc2GndOnTx",
                          "AnanAdc2FullAttOnTx",   // build 542
                          "AnanAdc1FullAttOnTx",   // build 561
                          "AnanTxBypassBpf", "AnanTxBypassBpf2", "AnanPsCouplerOnTx"}) {
        // "AnanMicPttOff" <-> field "ananMicPttOff"
        QString field = QString::fromLatin1(k);
        field[0] = field[0].toLower();
        const auto it = in.constFind(field);
        if (it == in.constEnd())
            continue;
        st.setValue(QLatin1String(k), it->toBool() ? QStringLiteral("True") : QStringLiteral("False"));
        any = true;
    }
    const anan::AnanModel was = m_ananModel;
    // Build 267: "Forcedly assign the radio", for the board this radio
    // reports. Turning it on starts from the model in use; the model choice is
    // taken only while it is on.
    const auto forceIt = in.constFind(QStringLiteral("ananForceModel"));
    if (forceIt != in.constEnd() && m_ananBoardId != 0) {
        const bool on = forceIt->toBool();
        st.setValue(anan::forceModelKey(m_ananBoardId), on ? QStringLiteral("True") : QStringLiteral("False"));
        if (on) {
            const auto m = anan::modelFromSetting(st.value(anan::forcedModelKey(m_ananBoardId), QString()).toString());
            const auto allowed = ananModelsForProtocol();
            if (!m || std::find(allowed.begin(), allowed.end(), *m) == allowed.end())
                st.setValue(anan::forcedModelKey(m_ananBoardId), QString::fromLatin1(anan::modelTraits(m_ananModel).key));
        }
        qCInfo(lcHl2) << "ANAN: forcedly assign the radio (reported board" << int(m_ananBoardId) << ")"
                      << (on ? "ON" : "OFF");
        any = true;
    }
    const auto modelIt = in.constFind(QStringLiteral("ananModel"));
    if (modelIt != in.constEnd() && m_ananBoardId != 0 && anan::forceModelOn(m_ananBoardId)) {
        const auto m = anan::modelFromSetting(modelIt->toString());
        const auto allowed = ananModelsForProtocol();
        if (m && std::find(allowed.begin(), allowed.end(), *m) != allowed.end()) {
            st.setValue(anan::forcedModelKey(m_ananBoardId), modelIt->toString());
            any = true;
        }
    }
    if (!any)
        return;
    st.save();
    resolveAnanModel();
    pushAnanModelOptions();
    pushAnanForcedBoard();
    if (m_ananModel != was && m_connected) {
        m_havePaVolts = m_havePaAmps = false;
        defineMeters();
        emit capabilitiesChanged();
    }
}

void Hl2Backend::pushAnanModelOptions()
{
    if (!m_metis)
        return;
    const auto& t = ananTraits();
    const auto& st = AppSettings::instance();
    auto on = [&st](const char* key, bool def) {
        return st.value(QLatin1String(key), def ? QStringLiteral("True") : QStringLiteral("False"))
                   .toString() == QLatin1String("True");
    };
    int bits = 0;
    if (t.orionMic) {
        if (on("AnanMicPttOff", false))  bits |= anan::kMicPttDisabled;
        if (on("AnanMicTipPtt", false))  bits |= anan::kMicTipIsPtt;
        if (on("AnanMicBias", false))    bits |= anan::kMicBiasOn;
    }
    if (t.xlrMic && on("AnanMicXlr", false))
        bits |= anan::kMicXlr;
    QMetaObject::invokeMethod(m_metis, "setMicControl", Qt::QueuedConnection, Q_ARG(int, bits));
    // Build 1208: the audio amplifier (the transport sends it only where the
    // board has it, over Protocol 2).
    QMetaObject::invokeMethod(m_metis, "setSpeakerAmpOff", Qt::QueuedConnection,
                              Q_ARG(bool, on("AnanSpkAmpOff", false)));
    QMetaObject::invokeMethod(m_metis, "setAdc1GroundOnTx", Qt::QueuedConnection,
                              Q_ARG(bool, on("AnanAdc2GndOnTx", true)));
    QMetaObject::invokeMethod(m_metis, "setAdc1FullAttOnTx", Qt::QueuedConnection,   // build 542
                              Q_ARG(bool, on("AnanAdc2FullAttOnTx", true)));
    QMetaObject::invokeMethod(m_metis, "setAdc0FullAttOnTx", Qt::QueuedConnection,   // build 561
                              Q_ARG(bool, on("AnanAdc1FullAttOnTx", true)));
    // Build 502.
    QMetaObject::invokeMethod(m_metis, "setTxBypassBpf", Qt::QueuedConnection,
                              Q_ARG(bool, on("AnanTxBypassBpf", false)));
    QMetaObject::invokeMethod(m_metis, "setTxBypassBpf2", Qt::QueuedConnection,
                              Q_ARG(bool, on("AnanTxBypassBpf2", false)));   // build 506
    QMetaObject::invokeMethod(m_metis, "setPsCouplerOnTx", Qt::QueuedConnection,
                              Q_ARG(bool, on("AnanPsCouplerOnTx", false)));
}

double Hl2Backend::ananFwdDisplayWatts(double watts) const
{
    // ANAN-100D port: Power Meter Calibration (ANAN Hardware page), per band,
    // -50..+50 %. Read on every reading, so a change shows at once.
    const QString band = m_currentBandKey == QLatin1String("8m") ? QStringLiteral("6m")
                                                                  : m_currentBandKey;
    const int pct = std::clamp(AppSettings::instance()
                                   .value(QStringLiteral("AnanPwrCal_") + band, 0).toInt(),
                               -50, 50);
    return watts * (1.0 + pct / 100.0);
}

std::optional<double> Hl2Backend::couplerSwr(int fwdRaw, int revRaw) const noexcept
{
    const double fwd = couplerWatts(fwdRaw);
    if (!(fwd > 0.0))
        return std::nullopt;
    const double rev = std::min(couplerRevWatts(revRaw), fwd * 0.998);
    const double rho = std::sqrt(rev / fwd);
    return (1.0 + rho) / (1.0 - rho);
}

QString Hl2Backend::radioDisplayName() const
{
    return QString::fromLatin1(ananTraits().key);
}

Hl2Backend::Hl2Backend(QObject* parent)
    : IRadioBackend(parent)
{
    m_tuningMinHz = kAnanTuningMinHz;
    m_tuningMaxHz = kAnanTuningMaxHz;
    // Build 1065: Radio Setup -> Filters, before any receive channel is built.
    applyOperatorFilterTaps("start");
    // ANAN-100D port: level references (see Hl2DbReference). The ADC
    // (LTC2208, no preamp) clips near +10 dBm; P2Transport maps the HL2
    // gain g to attenuation 20 - g, so dBm = dBFS + 10 + 20 - g, i.e. a
    // full-scale reference of +30 dBm against the "LNA gain". APPROXIMATE
    // until measured with a signal generator.
    // RF gain = -attenuation, so dBm = dBFS + 10 - gain.
    m_dbRef.setDefaultFullScaleDbm(10.0);
    // AGC ceiling FIXED at 0.6*AGC-T + 40 = 79 dB (default AGC-T 65;
    // deskHPSDR: 80), independent of ATT, as in Thetis/deskHPSDR.
    // Tried and rejected (28.10.2026): raising the ceiling with ATT. ATT
    // sits before the ADC, so the ADC's own noise is not attenuated; once
    // it dominates, a ceiling that grows with ATT makes the hiss LOUDER
    // with more attenuation. With a fixed ceiling, signals above the AGC
    // threshold keep their level and only sub-threshold noise follows ATT.
    m_dbRef.setAgcFollowsGain(false);
    m_dbRef.setExtraAgcCeilingDb(40.0);
    // The trace and S-meter show what reaches the ADC: ATT lowers the
    // noise floor on screen, which is what the AUTO loop holds on target.
    m_dbRef.setDisplayFollowsGain(false);
    m_dbRef.setLnaGainDb(0.0);
    m_lnaGainDb = 0;
    // THE DEFAULT CONTROL LAW, set here rather than as a member initialiser
    // because its sampling-bias budget is a logarithm of the gate period and
    // therefore not a constant expression. See installDefaultAutoGainLaw.
    //
    // Setting a law is not arming one: m_autoRfGainEnabled stays false, no
    // stream starts, and nothing about this installation's behaviour changes
    // until an operator switches the control on.
    installDefaultAutoGainLaw();

    // No parent: moveToThread() refuses an object that has one, and both of
    // these belong on the I/O thread rather than the GUI thread. They are
    // destroyed explicitly in the destructor after the thread is joined.
    // ANAN-100D port: openHPSDR Protocol 2 (the HL2's Protocol 1 client was
    // removed with HL2 support).
    // MicronSDR branch, build 921: a P2Transport that also runs the
    // Micron-TRX on USB when its Micron mode is set at connect; without it
    // every call is P2Transport's (micron/MicronTransport.h).
    m_metis = new micron::MicronTransport(nullptr);
    // MicronSDR branch, build 925: the band scope frames (I/O thread -> here).
    connect(static_cast<micron::MicronTransport*>(m_metis), &micron::MicronTransport::micronScopeFrame,
            this, [this](const QList<float>& db, double centerHz, double spanHz, int rate) {
        onMicronScopeFrame(db, centerHz, spanHz, rate);
    }, Qt::QueuedConnection);
    m_ananAdcTimer = new QTimer(this);
    m_ananAdcTimer->setInterval(300);
    connect(m_ananAdcTimer, &QTimer::timeout, this, [this] {
        if (!m_metis)
            return;
        // ADC overload (status byte 5, bits 0 / 1) for the panadapter's
        // warning (06.11): the time each ADC was last seen clipping.
        {
            auto& ui = anan::AnanUiState::instance();
            unsigned ovl = static_cast<anan::P2Transport*>(m_metis)->takeDisplayOverload();
            // Build 981: the Micron's ADC CLIP (RX0 packets) as ADC 1's bit.
            if (m_micron.load(std::memory_order_relaxed))
                ovl |= static_cast<micron::MicronTransport*>(m_metis)->takeMicronOverload();
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            for (int adc = 0; adc < 2; ++adc)
                if (ovl & (1u << adc))
                    ui.adcOverloadAtMs[adc] = now;
        }
        // Build 277: a board with one ADC has no ADC2 -- a stored "ADC2"
        // (from another radio, or chosen before) is ADC1 there, for the
        // transport, the attenuators, the antennas and the WIDE indicator
        // alike. The count is the profile's of the radio as driven, so a
        // forcedly assigned type brings its own.
        // Build 981: the Micron has one ADC (its attenuator, the overload
        // warning and AUTO ATT are ADC 1's), whatever ANAN model is set.
        const int numAdcs = m_micron.load(std::memory_order_relaxed)
            ? 1 : std::clamp(ananProfile().numAdcs, 1, 2);
        anan::AnanUiState::instance().numAdcs = numAdcs;
        anan::AnanUiState::instance().protocol1 = static_cast<anan::P2Transport*>(m_metis)->isProtocol1();   // build 439
        bool adcChanged = false;
        for (int rx = 0; rx < 2; ++rx) {
            const QString key = rx == 0 ? QStringLiteral("AnanRx1Adc")
                                        : QStringLiteral("AnanRx2Adc");
            const int adc = numAdcs >= 2
                && AppSettings::instance().value(key, 0).toInt() == 1 ? 1 : 0;
            m_ananAdc[rx] = adc;
            anan::AnanUiState::instance().rxAdc[rx] = adc;
            if (adc == m_ananAdcPushed[rx])
                continue;
            m_ananAdcPushed[rx] = adc;
            adcChanged = true;
            QMetaObject::invokeMethod(m_metis, "setReceiverAdc", Qt::QueuedConnection,
                                      Q_ARG(int, rx), Q_ARG(int, adc));
        }
        if (adcChanged && m_connected)
            publishWideState();
        // Build 248: the VFO flag's antenna buttons show these too (slice
        // state), so a change from the ANT panel is published to them.
        bool antChanged = false;
        // Build 728 (Thetis Alex.UpdateAlexAntSelection: `if (TRxAnt)
        // trx_ant = TxAnt[idx]`): with "Tx Ant" on the status bar, receive
        // on the transmit antenna while the two differ.
        const int storedRxAnt = std::clamp(
            AppSettings::instance().value(QStringLiteral("AnanRxAnt"), 0).toInt(), 0, 2);
        const int storedTxAnt = std::clamp(
            AppSettings::instance().value(QStringLiteral("AnanTxAnt"), 0).toInt(), 0, 2);
        const int rxAnt = anan::AnanUiState::instance().rxOnTxAnt ? storedTxAnt : storedRxAnt;
        if (rxAnt != m_ananRxAntPushed) {
            m_ananRxAntPushed = rxAnt;
            antChanged = true;
            QMetaObject::invokeMethod(m_metis, "setRxAntenna", Qt::QueuedConnection,
                                      Q_ARG(int, rxAnt));
        }
        const int txAnt = std::clamp(
            AppSettings::instance().value(QStringLiteral("AnanTxAnt"), 0).toInt(), 0, 2);
        if (txAnt != m_ananTxAntPushed) {
            // Build 1125 (operator, 20.12): another TX antenna (the ANT panel,
            // the VFO flag, the band's antenna), no PA protection hold.
            if (m_ananTxAntPushed >= 0)
                paProtectRelease("transmit antenna changed");
            m_ananTxAntPushed = txAnt;
            antChanged = true;
            QMetaObject::invokeMethod(m_metis, "setTxAntenna", Qt::QueuedConnection,
                                      Q_ARG(int, txAnt));
        }
        if (antChanged && m_connected)
            emitAllSliceState();
        // ANAN-100D port: LNA button (overlay ANT panel) -> Alex preamp bit.
        const bool lna = AppSettings::instance().value(QStringLiteral("AnanLna"), false).toBool();
        if (int(lna) != m_ananLnaPushed) {
            m_ananLnaPushed = int(lna);
            QMetaObject::invokeMethod(m_metis, "setLna", Qt::QueuedConnection, Q_ARG(bool, lna));
        }
        ananApplyCodecSettings();
        ananPushCwKeyer();
        ananPushAdcDitherRandom();   // build 439
        ananPushFm();                // build 1230
        // Read the id only while the TX thread is not rebuilding the channel
        // (WdspTxaGuard.h); a skipped tick is picked up by the next one.
        if (m_ps) {
            const wdsp::TxaShared txaHold;
            if (txaHold)
                m_ps->setTxChannel(m_txDsp ? m_txDsp->wdspChannelId() : -1,
                                   wdsp::txaGeneration().load(std::memory_order_acquire));
        }
        // ANAN-100D port: Thetis runs the TXA CFIR on every Protocol 2 radio.
        // Build 638 (operator, 23.11: "follow Thetis, do not switch this
        // filter on [for Protocol 1], touch nothing else"): Thetis
        // (cmaster.cs) runs it with the new-protocol firmware only -- it
        // makes up the Protocol 2 DUC's CIC droop. Protocol 1: off.
        const int cfirWanted = static_cast<anan::P2Transport*>(m_metis)->isProtocol1() ? 0 : 1;
        if (m_txDsp && cfirWanted != m_ananCfirPushed) {
            m_ananCfirPushed = cfirWanted;
            QMetaObject::invokeMethod(m_txDsp, "setCicCompensation", Qt::QueuedConnection,
                                      Q_ARG(bool, cfirWanted != 0));
        }
        // ANAN-100D port: the receivers' tuned frequencies for the User Out
        // RX row -- applyBandFilter() sends them on every tune; this catches
        // a path that sets a frequency without it (connect, restore).
        pushAnanTunedFrequencies();
        // ANAN-100D port: User Out matrices (Radio Setup -> Receive /
        // Transmit), pushed when anything in them changes.
        {
            auto& st = AppSettings::instance();
            QByteArray ocRx(anan::kOcBandCount, '\0'), ocTx(anan::kOcBandCount, '\0');
            QByteArray ocAct(anan::kOcPinCount, '\2');
            for (int b = 0; b < anan::kOcBandCount; ++b) {
                const QString band = QLatin1String(anan::kOcBandNames[b]);
                ocRx[b] = char(st.value(QStringLiteral("AnanOcRx_") + band, 0).toInt() & 0x7f);
                ocTx[b] = char(st.value(QStringLiteral("AnanOcTx_") + band, 0).toInt() & 0x7f);
            }
            // The TX matrix applies to any transmission (operator, 31.10):
            // every pin MOX+TUNE ('\2' above); the protocol keeps the actions.
            const QByteArray sig = ocRx + ocTx + ocAct;
            if (sig != m_ananOcPushed) {
                m_ananOcPushed = sig;
                QMetaObject::invokeMethod(m_metis, "setOpenCollectorMatrix", Qt::QueuedConnection,
                                          Q_ARG(QByteArray, ocRx), Q_ARG(QByteArray, ocTx),
                                          Q_ARG(QByteArray, ocAct));
            }
        }
        m_ananDuplex = AppSettings::instance().value(QStringLiteral("AnanDuplex"), QStringLiteral("False"))
                           .toString() == QLatin1String("True");
        // PA Level Calibration moved (settings page) or the band changed:
        // the drive follows at once, from the last level asked for.
        // Build 357: likewise when the transmitter moves onto or off a
        // transverter, or its power ceiling is edited (ananPaCalKey).
        if (m_ananLastDrivePercent >= 0 && m_ananPaCalApplied != ananPaCalKey())
            applyDrive(m_ananLastDrivePercent);
        {
            const int txAtt = std::clamp(
                AppSettings::instance().value(QStringLiteral("AnanTxAttenuationDb"), 31).toInt(), 0, 31);
            if (txAtt != m_ananTxAttPushed) {
                m_ananTxAttPushed = txAtt;
                QMetaObject::invokeMethod(m_metis, "setTxAttenuation", Qt::QueuedConnection,
                                          Q_ARG(int, txAtt));
            }
        }
        ananPushCodecMix();
        ananSyncUiState();
    });
    m_ananAdcTimer->start();
    m_codecMicDown = std::make_unique<fdv::HalfbandResampler>();
    m_codecComp = std::make_unique<ClientComp>();
    m_codecComp->prepare(24000.0);
    m_procComp = std::make_unique<ClientComp>();
    m_procComp->prepare(24000.0);
    m_procComp->setLimiterEnabled(true);
    m_procComp->setLimiterCeilingDb(-1.0f);
    applyCodecProcessor(false, 0);
    // ANAN-100D port (01.11): the radio microphone no longer comes here (it
    // crossed the GUI thread: every window stall emptied the DUC queue, a
    // click on the air). AnanTxEngine takes it on the transmit thread; see
    // the m_txThread set-up below.
    m_fdv = new fdv::FdvEngine;
    m_fdvTimer = new QTimer(this);
    m_fdvTimer->setInterval(50);
    connect(m_fdvTimer, &QTimer::timeout, this, [this] { fdvTick(); });
    m_fdvTimer->start();
    m_txDsp = new Hl2TxDsp(nullptr);
    pushTxCompressor();   // build 1089: the push applyCodecProcessor() above could not make
    // One receiver's state exists from construction so mode, passband and AGC
    // pushed before connect are kept; DSP chains are built in connectRadio()
    // once the receiver count is known. buildReceivers() keeps the state.
    m_ids.reset(1);
    m_rx.assign(1, Receiver{});

    // Transmit availability, decided once so it cannot change under a key.
    // Interactive runs can transmit; automation runs defer to the bridge's TX
    // gate (AETHER_AUTOMATION_ALLOW_TX) rather than an HL2-specific variable.
    const bool automation = qEnvironmentVariableIsSet("AETHER_AUTOMATION");
    // The bridge's TX gate has TWO sources and both must be honoured, or this
    // backend disagrees with the layer the operator actually configured:
    // AutomationServer::start() reads the env var, and MainWindow applies the
    // persisted GUI toggle through setTxAllowed(). Checking only the env var
    // meant the bridge would accept a key, log "key ptt ON" and return ok:true
    // while nothing keyed — a silent disagreement, which is worse than either
    // answer on its own.
    const bool automationAllowsTx =
        qEnvironmentVariableIsSet("AETHER_AUTOMATION_ALLOW_TX")
        || AutomationBridgeSettings::txAllowed();
    m_txAllowed = !automation || automationAllowsTx;
    // ANAN-100D port: P2Transport transmits (DUC0 at 192 ksps) under the
    // same gate as the HL2.
    if (m_txAllowed) {
        m_metis->enableTransmit(true);
        qInfo() << "Hl2Backend: transmit available"
                << (automation ? "(automation, ALLOW_TX)" : "(interactive)");
    } else {
        qInfo() << "Hl2Backend: transmit BLOCKED — automation bridge active "
                   "without AETHER_AUTOMATION_ALLOW_TX";
    }

    m_ioThread = new QThread(this);
    m_ioThread->setObjectName(QStringLiteral("hl2-io"));
    // ANAN-100D port (operator, 31.10: "the click is in the radio speaker,
    // full scale, as if DC piled up -- only with the mic PTT, never with
    // MOX"). The radio's own PTT switches its T/R relays at the press, BEFORE
    // the host hears of it; the receiver takes that switching transient
    // (the TX-attenuation bytes are 0) and demodulates it at RX gain, while
    // the host's RX mute is still on its way (status -> key -> mute, each a
    // queued hop), and the mixer's queue already holds it. With MOX the host
    // mutes first and keys after, so the transient is never heard. The
    // speaker diag confirmed it: peak 28553 of 32767 in the radio-PTT windows,
    // ~600 otherwise. So: at the press, on the I/O thread, drop the queued
    // receiver audio and blank receivers on the radio speaker for 250 ms
    // (MON still plays); the host's mute takes over from there.
    // ANAN-100D port: PureSignal (AnanPureSignal). The feedback pairs arrive
    // on the I/O thread and go straight to pscc there.
    m_ps = new anan::AnanPureSignal(this);
    m_ps->setTransport(m_metis);
    m_ps->setTxDsp(m_txDsp);
    static_cast<anan::P2Transport*>(m_metis)->setPsSink(
        [ps = m_ps](const double* tx, const double* rx, int n, double hw) { ps->feed(tx, rx, n, hw); });
    static_cast<anan::P2Transport*>(m_metis)->setRadioPttPressHook([this] {
        // The queue is NOT dropped (the 250 ms blank covers it) so the
        // speaker capture below still sees what it held.
        m_ioRxBlank = 2 * 6000;   // 250 ms, stereo samples at 24 kHz
        // ...and what is still held (80 ms) never leaves: the contact's
        // disturbance arrived before this status did.
        std::fill(m_ioSpkHold.begin(), m_ioSpkHold.end(), std::int16_t{0});
        // ...and the post-AetherRX feed: what is queued, and the next 250 ms
        // still on its way through the GUI thread and AudioEngine.
        anan::AnanCodecFeed::instance().blank(12000);
        m_spkCapArmed = true;
        // ...and the receivers themselves (PC audio, AGC): this hook runs on
        // the I/O thread, where the DSPs live.
        for (auto* dsp : m_ioDsps)
            if (dsp)
                dsp->pressBlank();
    });
    m_metis->moveToThread(m_ioThread);

    // ANAN fork build 373: the receive-audio mixer on a thread of its own.
    // No parent (moveToThread refuses one); deleted in the destructor after
    // the thread is joined.
    m_audioThread = new QThread(this);
    m_audioThread->setObjectName(QStringLiteral("anan-audio"));
    m_audioMixer = new Hl2AudioMixer;
    // Build 374: before the transmit thread below starts -- its callbacks
    // (MON, FreeDV) read these.
    m_audioMixer->setFdvEngine(m_fdv);   // FreeDV receive decoded on that thread
    // Build 375: and the radio's own loudspeaker from that thread too.
    m_audioMixer->setCodecSink([this](const std::vector<float>& pcm) { codecForwardAudioThread(pcm); });
    m_audioMixer->moveToThread(m_audioThread);
    m_audioThreadActive = AppSettings::instance()
                              .value(QStringLiteral("AnanAudioThread"), QStringLiteral("True"))
                              .toString() != QLatin1String("False");
    qCInfo(lcHl2) << "ANAN: receive audio is mixed on"
                  << (m_audioThreadActive ? "its own thread (anan-audio)"
                                          : "the backend's thread (AnanAudioThread=False)");
    // ANAN-100D port (operator, 01.11: "the transmitter in its own thread at
    // the highest priority, synchronised with the device -- as Thetis"):
    // AnanTxEngine and the modulator on "anan-tx". The radio's mic packets
    // come straight from the I/O thread and clock the DUC (see AnanTxEngine.h).
    {
        auto* p2 = static_cast<anan::P2Transport*>(m_metis);
        m_txEngine = new anan::AnanTxEngine(p2, m_txDsp);
        m_txEngine->wire();
        m_txEngine->setMicFromRadio(m_ananMicFromRadio);
        m_txEngine->setTestTone(m_ananTestTone);
        m_txEngine->setMicGainLinear(static_cast<float>(micSliderToLinear(m_micLevel)));
        m_txEngine->setContext(m_codecMicContext);
        // The safe prime until AnanTxEngine itself modulates a radio-mic block
        // (then 1536); PC-clocked audio sets it back (submitTxAudio path).
        p2->setTxPrimeSamples(kTxPrimeComputer, true);
        // Build 1088: TCI / DAX audio replaces the radio microphone.
        m_txEngine->clientAudioActive = [this]() {
            return m_txAudioClientLeveled.load(std::memory_order_relaxed);
        };
        m_txEngine->onMicLevel = [this](float peakDb, float rmsDb) {
            emit ananCodecMicLevel(peakDb, rmsDb);   // queued to the GUI's receivers
        };
        m_txEngine->onCaptureDone = [this](std::vector<float> raw, std::vector<float> mod, long long ptt,
                                           long long key) {
            QMetaObject::invokeMethod(this, [this, raw = std::move(raw), mod = std::move(mod), ptt, key]() mutable {
                ananWriteTxCapture(std::move(raw), std::move(mod), ptt, key);
            }, Qt::QueuedConnection);
        };
        m_txEngine->onFdvTx = [this](std::vector<float> mono, TxCoordinator::Context ctx) {
            // Build 374: here, on the transmit thread (FdvEngine is
            // thread-safe now). The path below is the one before it, kept for
            // AnanAudioThread=False.
            if (m_audioThreadActive) {
                fdvTxFromRadioMic(std::move(mono), ctx);
                return;
            }
            QMetaObject::invokeMethod(this, [this, mono = std::move(mono), ctx]() mutable {
                if (!m_fdv || !m_fdv->txRunning() || !m_txDsp)
                    return;
                // Build 343: `mono` is the radio microphone after MIC gain
                // (AnanTxEngine); its speech processing, then the encoder.
                // What comes out is the modem signal: engine-generated, no
                // microphone control acts on it.
                fdvSpeechProcess(mono);
                fdvPublishMod(mono);   // build 350
                m_fdv->processTx(mono);
                QMetaObject::invokeMethod(m_txDsp, [dsp = m_txDsp, mono = std::move(mono), ctx] {
                    dsp->processAudioBlock(mono, TxAudioSource::EngineGenerated, ctx);
                }, Qt::QueuedConnection);
            }, Qt::QueuedConnection);
        };
        m_txEngine->onMonitor = [this](const std::vector<float>& mon) {
            ananMonToCodec(mon);   // the codec: here, on the transmit thread
            // Build 374: the PC loudspeaker from here as well, straight to
            // the audio thread. The conditions of ananMonitorTx() as atomics:
            // m_monGainIo is 0 unless MON is on, above 0 and the receivers
            // are not playing instead (ananUpdateMonWanted).
            if (m_audioThreadActive && m_audioMixer && !mon.empty()) {
                const float g = m_monGainIo.load(std::memory_order_relaxed);
                if (g > 0.0f && m_keyedIo.load(std::memory_order_relaxed)) {
                    std::vector<float> stereo(mon.size() * 2);
                    for (std::size_t i = 0; i < mon.size(); ++i) {
                        const float v = std::clamp(mon[i] * g, -1.0f, 1.0f);
                        stereo[2 * i] = v;
                        stereo[2 * i + 1] = v;
                    }
                    QMetaObject::invokeMethod(m_audioMixer, [mixer = m_audioMixer, block = std::move(stereo)] {
                        mixer->passthrough(block);
                    }, Qt::QueuedConnection);
                }
            }
            QMetaObject::invokeMethod(this, [this, mono = mon] { ananMonitorTx(mono); },
                                      Qt::QueuedConnection);   // the PC speaker
        };
        connect(p2, &anan::P2Transport::codecMicReady, m_txEngine, &anan::AnanTxEngine::onMicPacket,
                Qt::QueuedConnection);
        // ANAN-100D port (operator, 06.11: one processing chain for both
        // microphones, the input switched at its start): with CDC selected
        // the radio's microphone goes to AudioEngine's TX voice chain, like
        // the computer's. On the I/O thread, straight from the packet: a
        // DC / hum / PTT-step high-pass (120 Hz, 2nd-order Butterworth --
        // input conditioning, as a sound card's driver does), then out.
        // AnanTxEngine still gets every packet: it clocks the DUC.
        connect(p2, &anan::P2Transport::codecMicReady, this, [this](const std::vector<float>& s48) {
            if (!m_ananCodecToChain.load(std::memory_order_relaxed) || s48.empty())
                return;
            static const auto coef = [] {
                constexpr double kPi = 3.14159265358979323846;
                const double k = std::tan(kPi * 120.0 / 48000.0), q = 1.0 / std::sqrt(2.0);
                const double norm = 1.0 / (1.0 + k / q + k * k);
                return std::array<double, 5>{norm, -2.0 * norm, norm, 2.0 * (k * k - 1.0) * norm,
                                             (1.0 - k / q + k * k) * norm};
            }();
            QByteArray out(static_cast<int>(s48.size() * sizeof(float)), Qt::Uninitialized);
            auto* o = reinterpret_cast<float*>(out.data());
            for (std::size_t i = 0; i < s48.size(); ++i) {
                const double x = s48[i];
                double y = coef[0] * x + coef[1] * m_cdcHpX1 + coef[2] * m_cdcHpX2 - coef[3] * m_cdcHpY1
                         - coef[4] * m_cdcHpY2;
                if (std::abs(y) < 1e-20)
                    y = 0.0;
                m_cdcHpX2 = m_cdcHpX1;
                m_cdcHpX1 = x;
                m_cdcHpY2 = m_cdcHpY1;
                m_cdcHpY1 = y;
                o[i] = static_cast<float>(y);
            }
            emit ananCodecMicPcm(out);
        }, Qt::DirectConnection);
        m_txThread = new QThread(this);
        m_txThread->setObjectName(QStringLiteral("anan-tx"));
        m_txDsp->moveToThread(m_txThread);
        m_txEngine->moveToThread(m_txThread);
        AetherSDR::startStreamThread(m_txThread);
#ifdef Q_OS_WIN
        m_txThread->setPriority(QThread::TimeCriticalPriority);
#endif
    }
    // The copy of the mix for everything that is not the loudspeaker: the
    // recorder and decoders behind RadioModel (publishLegacyAudio) and the
    // radio's codec when its own mixer is off (FreeDV).
    connect(m_audioMixer, &Hl2AudioMixer::mixedBlockReady, this,
            [this](const std::vector<float>& pcm) {
        publishLegacyAudio(floatBytes(pcm));
        // Build 375: the radio's codec is fed by the mixer thread itself
        // (the codec sink, set where the mixer is created).
    });
    connect(m_audioMixer, &Hl2AudioMixer::fdvInput, this,
            [this](int ddc, const std::vector<float>& pcm) { fdvDecodeForMixer(ddc, pcm); });
    // ANAN fork build 591: a receiver's NNR / DFNR gain, for the NR GAIN
    // strip -- the same way as its NR2's (build 590).
    connect(m_audioMixer, &Hl2AudioMixer::rxNrGain, this, [this](int ddc, float gain) {
        for (int ui = 0; ui < 8; ++ui) {
            if (ddcForSlice(ui) == ddc) {
                emit meterUpdate(QStringLiteral("ANAN:NR2GAIN%1").arg(ui), gain);
                return;
            }
        }
    });
    // After IRadioBackend's own handler (connected in its constructor, so it
    // runs first and m_pcmLive is already set).
    connect(this, &IRadioBackend::connected, this, [this] {
        pushAudioMix();
        QMetaObject::invokeMethod(m_audioMixer, "startStream", Qt::QueuedConnection);
    });
    connect(this, &IRadioBackend::disconnected, this, [this] {
        pushAudioMix();
        QMetaObject::invokeMethod(m_audioMixer, "stopStream", Qt::QueuedConnection);
    });
    AetherSDR::startStreamThread(m_audioThread);
#ifdef Q_OS_WIN
    // Below the I/O thread (which feeds it) and above everything else.
    m_audioThread->setPriority(QThread::HighestPriority);
#endif
    AetherSDR::startStreamThread(m_ioThread);   // High QoS; see AppActivity.h
#ifdef Q_OS_WIN
    // ANAN-100D port (operator, 29.10): the radio I/O thread carries the
    // codec audio and must not be preempted by GUI work. Windows only --
    // on macOS an explicit priority cancels the QoS class (AppActivity.h).
    m_ioThread->setPriority(QThread::TimeCriticalPriority);
    // As Thetis does: the whole process at HIGH priority class.
    SetPriorityClass(GetCurrentProcess(), 0x00000080UL);   // HIGH_PRIORITY_CLASS
#endif

    // The rate-change build thread — see the member declarations. Started here
    // and never restarted: it is idle except during a pan-bandwidth crossing,
    // and creating it lazily would put a thread start inside the one path whose
    // whole purpose is to not make the operator wait.
    m_dspBuildThread = new QThread(this);
    m_dspBuildThread->setObjectName(QStringLiteral("hl2-dsp-build"));
    m_dspBuildContext = new QObject();   // nullptr parent: moveToThread requires it
    m_dspBuildContext->moveToThread(m_dspBuildThread);
    // Same High QoS as the io thread: this one holds the FFTW planner mutex the
    // io thread takes in WdspChannel::setShift, so lower would be a priority
    // inversion. Idle except during a rebuild.
    AetherSDR::startStreamThread(m_dspBuildThread);

    // THE UNKEY HOLD. Single-shot and parented here, so it lives and fires on
    // this object's thread — the same thread applyKeying() runs on, which is
    // what lets a re-key stop it with a plain call and no lock.
    m_unkeyUnmuteTimer = new QTimer(this);
    m_unkeyUnmuteTimer->setSingleShot(true);
    connect(m_unkeyUnmuteTimer, &QTimer::timeout, this, [this] {
        // BELT AND BRACES WITH THE STOP IN applyKeying(). A re-key inside the
        // window stops this timer, so reaching here while keyed should be
        // impossible — but "should be impossible" is how a hold turns into an
        // unmute in the middle of a transmission, and this costs one test.
        if ((m_keyed || m_radioPtt) && !m_txMonitor) {
            return;
        }
        applyRxAudioMute(false);
    });

    m_txTailTimer = new QTimer(this);
    m_txTailTimer->setSingleShot(true);
    connect(m_txTailTimer, &QTimer::timeout, this, &Hl2Backend::finishTxTail);

    // Build 762: the panadapter frame-path line, once a minute.
    m_specDiagTimer = new QTimer(this);
    m_specDiagTimer->setInterval(60000);
    connect(m_specDiagTimer, &QTimer::timeout, this, &Hl2Backend::spectrumDiagTick);
    m_specDiagTimer->start();

    m_cwHangTimer = new QTimer(this);
    m_cwHangTimer->setSingleShot(true);
    connect(m_cwHangTimer, &QTimer::timeout, this, [this] {
        if (!m_cwAutoKeyed) {
            return;
        }
        m_cwAutoKeyed = false;
        const TxCoordinator::Completion completion = std::exchange(m_cwHangCompletion, {});
        // applyKeying() directly with cwBreakIn true (setKeying() hard-codes
        // false), so the QSK branch in applyKeying() sees this unkey. On the
        // wire an unkey is identical either way: MetisClient::setMoxImpl()
        // reads cwBreakIn only when keying.
        applyKeying(false, m_cwHangOperation, completion, /*cwBreakIn=*/true);
    });

    // Raw IQ -> the per-receiver DSP chains. ONE connection for every receiver,
    // rather than one per receiver, because the demux has already happened at
    // the wire: blocks[i] is DDC i. Fanning out here keeps the sample path a
    // direct call on the I/O thread (no queue, no GUI thread) and means adding a
    // receiver does not add a connection that could be missed on a rebuild.
    connect(m_metis, &MetisClient::iqBlocksReady, this,
            [this](const std::vector<std::vector<std::complex<float>>>& blocks) {
        // m_ioDsps, NOT m_rx. This lambda is a DirectConnection from a signal
        // emitted by m_metis, which lives on the I/O thread — so this body runs
        // THERE, and m_rx belongs to the GUI thread. See publishIoDsps().
        if (!blocks.empty())
            ananUnkeyIqFeed(blocks[0]);
        // Build 633: the frequency calibration's capture (upright: conjugated).
        if (m_fcalArmed.load(std::memory_order_acquire)) {
            const int fr = m_fcalRxIo.load(std::memory_order_relaxed);
            if (fr >= 0 && static_cast<std::size_t>(fr) < blocks.size()) {
                std::size_t w = m_fcalFill.load(std::memory_order_relaxed);
                for (const auto& v : blocks[static_cast<std::size_t>(fr)]) {
                    if (w >= m_fcalBuf.size())
                        break;
                    m_fcalBuf[w++] = std::conj(v);
                }
                m_fcalFill.store(w, std::memory_order_relaxed);
                if (w >= m_fcalBuf.size())
                    m_fcalArmed.store(false, std::memory_order_release);
            }
        }
        // Build 466: receivers whose DDC PureSignal holds (ANAN RX3 / RX4
        // while transmitting) get silence, demodulated but not displayed.
        const std::uint32_t held = m_metis->heldReceiverMask();
        const std::size_t n = std::min(blocks.size(), m_ioDsps.size());
        for (std::size_t i = 0; i < n; ++i) {
            if (m_ioDsps[i])
                m_ioDsps[i]->processIqBlock(blocks[i], !(held & (1u << i)));
        }
        // Build 222: TCI I/Q (CW Skimmer etc.), only for receivers asked for.
        const std::size_t taps = std::min(blocks.size(), kTciIqTaps);
        for (std::size_t i = 0; i < taps; ++i) {
            if (m_tciTaps[i].channel != 0 && !(held & (1u << i)))
                tciIqTap(i, blocks[i]);
        }
    }, Qt::DirectConnection);

    // EP6 interleaves every active DDC. Invalidate each partial FFT before
    // the discontinuous datagram's samples arrive, including rewinds and
    // duplicates. Like iqBlocksReady above, this runs on the I/O thread and
    // uses its published DSP list (not the GUI thread's m_rx).
    connect(m_metis, &MetisClient::rxSequenceGap, this, [this](quint32) {
        for (auto* dsp : m_ioDsps) {
            if (dsp) {
                dsp->onSequenceGap();
            }
        }
    }, Qt::DirectConnection);

    // Link lifecycle: first EP6 -> connected; stop -> disconnected.
    connect(m_metis, &MetisClient::linkUp, this, [this] {
        m_connected = true;
        // Build 194: the protocol the radio answered with. Over Protocol 1 the
        // DDCs stop at 384 ksps; a wider span left from a Protocol 2 session
        // comes down to it (the radio streams 384 already).
        {
            const bool p1 = static_cast<anan::P2Transport*>(m_metis)->isProtocol1();
            const bool was = m_ananP1.exchange(p1, std::memory_order_relaxed);
            // Build 267: the board the session's radio reported (the unicast
            // probe at connect can go unanswered); the model follows it.
            const int reported = static_cast<anan::P2Transport*>(m_metis)->reportedBoardId();
            if (reported > 0 && reported != int(m_ananBoardId)) {
                m_ananBoardId = static_cast<std::uint8_t>(reported);
                QTimer::singleShot(0, this, [this] {
                    resolveAnanModel();
                    // ANAN fork build 1091: the model's mic / ADC options
                    // (mic bias, PTT, XLR, ADC on TX) follow the model -- they
                    // were sent at connect for the board the unicast probe
                    // reported (or none), so a radio known only here lost its
                    // "Mic bias" until the box was clicked again.
                    pushAnanModelOptions();
                    emit capabilitiesChanged();
                });
            }
            if (p1 && m_sampleRateHz > 384000) {
                QTimer::singleShot(0, this, [this] {
                    qCWarning(lcHl2) << "ANAN: Protocol 1 radio -- span" << m_sampleRateHz / 1000
                                     << "kHz is not available, 384 kHz";
                    applyPanBandwidth(384000.0);
                });
            }
            if (p1 != was)
                QTimer::singleShot(0, this, [this] {
                    resolveAnanModel();   // build 267: a forced model must suit the protocol
                    pushAnanModelOptions();   // build 1091
                    emit capabilitiesChanged();
                });
        }
        // #5594 (M1): seed the announcement baseline at the connect edge. The
        // connect itself republishes capabilities through connectionStateChanged,
        // so this value is already described — recording it here is what stops
        // the first zoom that does NOT move the ceiling from announcing anyway.
        m_ceilingAnnouncer.seed(receiverCeiling());
        // Started here rather than in connectRadio(): before the first EP6 there
        // is no link to describe, and ticking through the connect attempt would
        // publish a "reported" snapshot of zeros that reads as a dead link
        // rather than as one that has not come up yet.
        m_link = LinkStats{};
        m_linkRxPacketsAtLastTick = 0;
        // Fresh session: the stall clock must start now. Left over from a
        // previous connection it would read minutes, and the first poll-state
        // tick of a healthy new stream would declare it stalled.
        m_rxPacketsAtLastAdvance = 0;
        m_rxAdvanceClock.restart();
        // The bandscope belongs to the session: start() comes up with
        // wide_spectrum clear and ep4_seq_no restarted. A linkUp without
        // start() (EP6 resumed after a watchdog linkDown) also holds, because
        // the silence watchdog ends the gate's intent too.
        resetBandscopeMirrors();
        m_linkStatsTimer->start();
        // ANAN-100D port (operator, 03.11: "the link dropped and came back,
        // RF Power went to 100 %"). A link that drops and resumes inside the
        // session (no connectRadio(), so no band-memory seed) still ends in
        // RadioModel::onDisconnected(), which resets TransmitModel to its
        // default of 100; at connected() RadioModel pushes that 100 down as
        // if the operator had asked for it -- drive 62 -> 150 of 255 on the
        // air (log 20:40:57). Re-publish the operator's power FIRST, so the
        // push is a value-identical echo that setTxPower() declines.
        {
            TransmitDelta delta;
            delta.rfPower = std::clamp(m_rfPowerPercent, 0, 100);
            if (m_tunePowerPercent >= 0)
                delta.tunePower = std::clamp(m_tunePowerPercent, 0, 100);
            emit transmitChanged(delta);
        }
        emit connected();
        publishTransverters();   // build 317: after connected(), which resets the model
        // Publish slice/pan state after connected(): RadioModel::onConnected()
        // wipes earlier emissions. Order: pans first, since RadioModel drops
        // pushInitialState()'s zoom limits for a pan that does not exist yet
        // (only panCenterBandwidthChanged materialises it); then
        // pushInitialState() derives passbands (#4484); then slice state.
        // emitPanState() reads nothing pushInitialState() changes.
        // MicronSDR branch, build 925: the band scope's rate for the view the
        // session comes up with (a remembered zoom), before the pan state.
        if (m_micron.load(std::memory_order_relaxed) && !m_rx.empty()) {
            Receiver& r0 = m_rx[0];
            micronFitScope(0, r0, r0.zoomViewHz > 0.0 ? r0.zoomViewHz : panViewHz(r0));
        }
        emitAllPanState();
        pushInitialState();
        emitAllSliceState();
        defineMeters();
        // Once per connect, after receiver A is published: the remembered
        // notches and receivers B.. come back through the operator's own paths.
        replayRestoredSession();
        // Tell the IO board where we came up. applyBandFilter() is NOT called on
        // this path — the connect-time filter byte is primed straight into
        // MetisClient::Params instead — so without this the board would hold
        // whatever the last session left it, and an amplifier would stay on that
        // band until the operator's first retune. Placed after pushInitialState()
        // so the receiver frequencies it reads are the restored ones.
        applyIoBoardFrequency();
        // At connect there is one receiver, so this is always "not wide" — but
        // it is published rather than assumed, so the indicator starts from a
        // stated value instead of whatever the widget happened to hold.
        publishWideState();
        // A no-op for a loop that is off and for a law that does not read the
        // bandscope (the ANAN's "ramp" law). The ANAN's AUTO attenuator is the
        // noise-floor loop (ananAutoAttStep), restored from AnanUiState.
        applyBandscopeForAutoGain();
    });
    connect(m_metis, &MetisClient::radioPttChanged, this, &Hl2Backend::onRadioPttChanged);
    connect(m_metis, &MetisClient::txScopeFrameReady, this,
            [this](const QList<float>& dbfs, double centreHz) {
        emit ananTxScopeFrame(dbfs, centreHz / 1e6);
    });
    connect(m_metis, &MetisClient::linkDown, this, [this] {
        // No link, no observation: a PTT the radio last reported ends here, so the
        // model never stays in transmit on a radio it can no longer hear.
        onRadioPttChanged(false);
        // The PA temperature pole belongs to the SESSION. Left standing, the
        // first sample of the next stream would be averaged against a reading
        // from before the drop — kPaTempAlpha would drag a cold radio toward a
        // temperature it had an hour ago, and the row would take several
        // samples to tell the truth. Clearing it makes the next reading seed
        // the filter instead of blending with history.
        m_havePaTemp = false;
        m_paTempC = 0.0;
        m_haveSupplyVolts = false;
        m_supplyVolts = 0.0;
        m_havePaVolts = m_havePaAmps = false;
        anan::AnanUiState::instance().sampleRateHz = 0;   // rate label off
        if (m_connected) {
            m_connected = false;
            m_ceilingAnnouncer.reset();   // #5594 (M1): re-seeded on the next connect
            m_linkStatsTimer->stop();
            resetIoBoardSchedule();
            resetBandscopeMirrors();
            emit disconnected();
        }
    });
    // F4 (#4448): the radio never sent EP6 within the connect deadline — off,
    // unreachable, or already streaming to another client. Surface it as a
    // connection error and stop the Metis client so it does not sit half-open
    // paying out C&C at a radio that will never answer.
    connect(m_metis, &MetisClient::connectFailed, this, [this](const QString& reason) {
        invalidateTxDspConfiguration();
        // This handler runs on the MAIN thread (queued from the io thread), but
        // m_metis lives on the io thread — stop() touches its socket and timers,
        // so it must run THERE, not here. A direct call is the affinity bug the
        // destructor also guards against.
        QMetaObject::invokeMethod(m_metis, "stop", Qt::QueuedConnection);
        m_connected = false;
        m_ceilingAnnouncer.reset();   // #5594 (M1): re-seeded on the next connect
        m_linkStatsTimer->stop();
        resetIoBoardSchedule();
        resetBandscopeMirrors();
        emit connectionError(QStringLiteral("%1: %2").arg(radioDisplayName(), reason));
    });

    // Per-receiver DSP outputs are wired in buildReceivers(), because the
    // receivers do not exist yet. Everything below is radio-wide.
    //
    // Modulated IQ -> the wire, and MON: AnanTxEngine on the transmit thread
    // (AnanTxEngine::wire(), set up with m_txThread).
    connect(m_txDsp, &Hl2TxDsp::micPeak, this,
            [this](float dbfs) {
        emit meterUpdate(QStringLiteral("TX:MICPEAK"), dbfs);
        // Loudest thing the operator said this transmission. Evaluated at unkey
        // (setKeying) against the ALC's target peak — a PER-BLOCK test would
        // fire on every normal transmission, because the pauses between words
        // sit far below the target by definition. The MAXIMUM across the over
        // is the only reading that answers "did any of this modulate".
        if (m_keyed)
            m_txMicPeakMaxDbfs = std::max(m_txMicPeakMaxDbfs, dbfs);
    });
    // The post-ALC audio peak — the level handed to the modulator, not the
    // envelope it puts on the wire.
    //
    // MeterModel's TX:ALC is a LEVEL in dBFS, not a gain, which is why this is
    // fed from alcPeak() and not from the alcGain() signal sitting next to it.
    // alcGain answers "how hard is the ALC working"; the gauge asks "how close
    // to full modulation am I", and on a chain whose ALC targets 0.85 those two
    // move in opposite directions.
    connect(m_txDsp, &Hl2TxDsp::alcPeak, this, [this](float dbfs) {
        // ANAN-100D port: kept for healthSnapshot(); the TX:ALC gauge shows
        // the transmitted envelope (txEnvelopePeak below) -- this level is the
        // microphone before the TXA compressor, and it falls whenever the
        // voice does, which is not what an ALC gauge means.
        m_alcPeakDbfs = dbfs;
    });
    connect(m_metis, &MetisClient::txEnvelopePeak, this, [this](float dbfs) {
        // Build 350: not while FreeDV transmits -- the modem signal is always
        // at full scale; the gauge shows the speech into the encoder then
        // (fdvPublishMod).
        if (m_keyed && !(m_fdv && m_fdv->txRunning()))
            emit meterUpdate(QStringLiteral("TX:ALC"), dbfs);
    });
        // The gain the ALC applies, a separate meter from TX:ALC (a level):
        // they move in opposite directions. Mirrored into m_alcGainDb for
        // healthSnapshot() and published as TX:ALCGAIN for MeterModel.
    connect(m_txDsp, &Hl2TxDsp::alcGain, this, [this](float db) {
        m_alcGainDb = db;
        emit meterUpdate(QStringLiteral("TX:ALCGAIN"), db);
    });
    // The modulator's own copy of the mic gain, for healthSnapshot(). Reported
    // ALONGSIDE m_micLevel rather than instead of it: the operator's request and
    // the modulator's state are different facts, and a diagnosis needs to see
    // them disagree. See Hl2TxDsp::micGainChanged.
    connect(m_txDsp, &Hl2TxDsp::micGainChanged, this,
            [this](double linear) { m_appliedMicGainLinear = linear; });

    connect(m_metis, &MetisClient::telemetryUpdated, this,
            [this](const Hl2Telemetry& t) { publishTelemetry(t); });

    // Stream-free telemetry is owned by RadioModel (setTelemetryService()) so
    // it works with no backend; this timer tells it what the IQ path is doing.
    // Never stopped, unlike the link-stats timer, which stops in exactly the
    // cases the poller exists for. hl2_telemetry_wire_test pins its effect.
    auto* pollStateTimer = new QTimer(this);
    pollStateTimer->setInterval(kTelemetryPollStateIntervalMs);
    connect(pollStateTimer, &QTimer::timeout, this, &Hl2Backend::updateTelemetryPollState);
    pollStateTimer->start();
    // Mirror the drop counter onto this thread so healthSnapshot() can read it
    // without touching an object that lives on the I/O thread.
    connect(m_metis, &MetisClient::dropsUpdated, this,
            [this](quint64 drops) { m_drops = drops; });
    // Same mirror, for the transport counters linkStats() reports. The wire
    // shape is translated to the seam shape HERE, so linkStats() is a plain
    // read of a value that already lives on the reader's thread.
    connect(m_metis, &MetisClient::linkCountersUpdated, this,
            [this](const MetisClient::LinkCounters& c) {
        // `reported` and `alive` are deliberately NOT set here — they are
        // statements about the connection and the tick, not about the counters,
        // and both publishers below own them.
        m_link.rxBytes = static_cast<qint64>(c.rxBytes);
        m_link.txBytes = static_cast<qint64>(c.txBytes);
        // The stall clock is restarted HERE, in the mirror, and only on an
        // actual advance -- linkCountersUpdated fires on its own cadence whether
        // or not EP6 moved, so "a publish arrived" is not "packets arrived".
        if (c.rxPackets != m_rxPacketsAtLastAdvance) {
            m_rxPacketsAtLastAdvance = c.rxPackets;
            m_rxAdvanceClock.restart();
        }
        m_link.rxPackets = c.rxPackets;
        m_link.rxPacketsLost = c.drops;
        // Protocol 1 is a one-way stream with no request/response exchange: EP2
        // goes out on a wall clock and EP6 comes back free-running, and no frame
        // in either direction answers a specific frame in the other. There is
        // therefore no round trip to time, and -1 says exactly that rather than
        // presenting a 0 that every readout formats as "< 1 ms".
        m_link.rttMs = -1;
        m_link.gapMs = c.meanGapMs;
        m_link.gapMaxMs = c.maxGapMs;
        // Jitter as the SPREAD of delivery within the window. On a stream with
        // no round trip this is the honest latency-variation figure: a healthy
        // link delivers on a metronome and reads a fraction of a millisecond,
        // while a congested one stalls and resumes — which is precisely what the
        // operator hears. Undefined until a window has closed with samples in it.
        m_link.jitterMs = (c.maxGapMs >= 0 && c.meanGapMs >= 0)
                              ? c.maxGapMs - c.meanGapMs
                              : -1;
        m_link.localEndpoint = c.localEndpoint;
        // The bandscope's counters ride this same publish rather than a signal
        // or a timer of their own — the point of putting them on LinkCounters.
        // They stay off LinkStats: see the members' comment in the header.
        // The GATE's state as the client has it, not the request this backend
        // made. See LinkCounters::bandscopeEnabled.
        m_bandscopeEnabled = c.bandscopeEnabled;
        m_ep4Packets = c.ep4Packets;
        m_ep4Drops = c.ep4Drops;
        m_ep4Rewinds = c.ep4Rewinds;
        m_ep4Blocks = c.bandscopeBlocks;
        m_ep4Timeouts = c.bandscopeTimeouts;
        // The silence watchdog's recovery record. It rides this publish for the
        // reason the bandscope's counters do -- no signal and no timer of its
        // own -- and it has to ride SOMETHING, because a recovery that works is
        // invisible by construction: m_linkUp never drops, so no linkDown and
        // no linkUp fires and nothing republishes. These two numbers are the
        // whole trace it leaves.
        m_silenceRecoveryAttempts = c.silenceRecoveryAttempts;
        m_silenceRecoveriesCompleted = c.silenceRecoveriesCompleted;
    });

    // ONE ACCEPTED BANDSCOPE BLOCK, mirrored onto the GUI thread. The same
    // pattern as m_drops and m_link above and for the same reason: MetisClient
    // lives on the hl2-io thread.
    //
    // It arrives about once a second — the gate's duty cycle, not the packet
    // rate — so it needs no throttle of its own, and it drives NOTHING. There
    // is no consumer but healthSnapshot()'s rows, which IRadioBackend.h binds
    // to display.
    connect(m_metis, &MetisClient::bandscopeBlockReady, this,
            [this](const AetherSDR::hl2::Ep4Stats& block) {
        m_bandscopeBlock = block;
        m_bandscopeBlockClock.restart();
    });

    // The on-demand frame's two answers. Both consume the outstanding request
    // id, so exactly one of extensionResult / extensionError goes out per
    // bandscope.frame call and the next caller is not blocked by a request
    // that was already answered.
    connect(m_metis, &MetisClient::bandscopeFrameReady, this,
            [this](const QList<float>& samples) {
        const quint64 id = m_bandscopeFrameRequest;
        m_bandscopeFrameRequest = 0;
        if (id == 0)
            return;   // the request was already failed out from under us
        emit extensionResult(id, QVariantMap{
            {QStringLiteral("samples"), QVariant::fromValue(samples)},
            // The converter's sample rate, so the consumer does not have to
            // know the gateware's clock to label an axis. First Nyquist zone:
            // the 2048-point transform of this spans DC..38.4 MHz.
            {QStringLiteral("sampleRateHz"), AetherSDR::hl2::kAdcSampleRateHz},
            // UNCALIBRATED AND PRE-DDC — carried in the reply so a consumer
            // cannot claim otherwise by omission. Nothing has compared these
            // levels against a real band (the study's Procedure C, which needs
            // a live antenna and is not scheduled).
            {QStringLiteral("calibrated"), false},
        });
    });
    connect(m_metis, &MetisClient::bandscopeFrameFailed, this,
            [this](const QString& reason) {
        const quint64 id = m_bandscopeFrameRequest;
        m_bandscopeFrameRequest = 0;
        if (id != 0)
            emit extensionError(id, reason);
    });

    // `ioboard.status`'s two answers, consuming the outstanding id like
    // bandscope.frame's above.
    connect(m_metis, &MetisClient::ioBoardStatusReady, this, [this](quint32 registers) {
        const quint64 id = std::exchange(m_ioBoardStatusRequest, 0);
        if (id == 0) {
            return;
        }
        const AetherSDR::hl2::IoBoardStatus s = AetherSDR::hl2::decodeIoBoardStatus(registers);
        if (!s.fromBoard()) {
            emit extensionError(id, QStringLiteral("No IO board answered."));
            return;
        }
        emit extensionResult(id, QVariantMap{
            {QStringLiteral("inputPins"), s.inputPins},
            {QStringLiteral("receiving"), s.receiving()},
            {QStringLiteral("in1"), s.input(1)},
            {QStringLiteral("in2"), s.input(2)},
            {QStringLiteral("in3"), s.input(3)},
            {QStringLiteral("in4"), s.input(4)},
            {QStringLiteral("in5"), s.input(5)},
            {QStringLiteral("antennaTuner"), s.antennaTuner},
            {QStringLiteral("fault"), s.fault},
            {QStringLiteral("firmwareMajor"), s.firmwareMajor},
        });
    });
    connect(m_metis, &MetisClient::ioBoardStatusFailed, this, [this](const QString& reason) {
        const quint64 id = std::exchange(m_ioBoardStatusRequest, 0);
        if (id != 0) {
            emit extensionError(id, reason);
        }
    });

    m_linkStatsTimer = new QTimer(this);
    m_linkStatsTimer->setInterval(kLinkStatsIntervalMs);
    connect(m_linkStatsTimer, &QTimer::timeout, this, &Hl2Backend::publishLinkStats);
}

void Hl2Backend::publishLinkStats()
{
    // Fresh packets since the last tick: the heartbeat's proof of life.
    // Computed here because it consumes the previous value, and stored on
    // m_link so the linkStats() getter (the `liveness` verb) sees it too.
    m_link.alive = m_connected && m_link.rxPackets != m_linkRxPacketsAtLastTick;
    m_linkRxPacketsAtLastTick = m_link.rxPackets;
    LinkStats s = m_link;
    // The link is REPORTED from the moment we are connected, even before the
    // first counter snapshot has crossed from the I/O thread. Otherwise the
    // consumer's first tick sees reported=false, keeps its Flex sources, and
    // renders the blank readout this whole path exists to fix.
    s.reported = true;
    emit linkStatsUpdated(s);
}

Hl2LinkState Hl2Backend::telemetryLinkState() const
{
    // How long the EP6 counter has sat still. An invalid clock means nothing has
    // ever advanced it; while connected that is a stream which never came up,
    // which is a stall by any reading, so it is reported as one rather than
    // being excused as "no data yet".
    const long long sinceAdvance =
        m_rxAdvanceClock.isValid() ? m_rxAdvanceClock.elapsed() : kStreamStallDeclareMs;

    // Held by another client, from the latest discovery reply's streaming bit
    // (status byte 0x03). Only meaningful while we are not streaming, since
    // our own session sets it too.
    std::optional<DiscoveryReply> reply;
    if (m_telemetryService)
        reply = m_telemetryService->lastReply();
    const bool heldByOther =
        m_pollTargetHeldByOther || (!m_connected && reply && reply->streaming);

    return hl2LinkStateFor(m_connected, heldByOther, sinceAdvance);
}

void Hl2Backend::updateTelemetryPollState()
{
    if (!m_telemetryService)
        return;

    // The link state. Demand belongs to the service: it is recorded by the
    // health read itself, which every consumer performs and none can forget.
    const Hl2LinkState state = telemetryLinkState();
    m_telemetryService->setLinkState(state);

    // Publish RAD:PATEMP from the poller when in-band telemetry is not live,
    // so the needle does not freeze. Raw, not fed into m_paTempC, whose filter
    // belongs to the in-band session. With no reading at all the needle still
    // holds (the meter seam has no "unknown"); the health row shows the gap.
    if (state == Hl2LinkState::Streaming)
        return;   // in-band owns the meter whenever it is live
    const std::optional<DiscoveryReply> reply = m_telemetryService->lastReply();
    if (reply && reply->temperatureRaw)
        emit meterUpdate(QStringLiteral("RAD:PATEMP"),
                         hl2TemperatureCelsius(*reply->temperatureRaw));
}

void Hl2Backend::setTelemetryPollTarget(const QHostAddress& addr, bool heldByOther)
{
    m_pollTargetHeldByOther = heldByOther;
    if (m_telemetryService)
        m_telemetryService->setTarget(addr);
    updateTelemetryPollState();
}

IRadioBackend::LinkStats Hl2Backend::linkStats() const
{
    LinkStats s = m_link;
    s.reported = m_connected;
    return s;
}

Hl2Backend::Receiver* Hl2Backend::rx(int ddc)
{
    if (ddc < 0 || ddc >= static_cast<int>(m_rx.size()))
        return nullptr;
    return &m_rx[static_cast<std::size_t>(ddc)];
}

const Hl2Backend::Receiver* Hl2Backend::rx(int ddc) const
{
    if (ddc < 0 || ddc >= static_cast<int>(m_rx.size()))
        return nullptr;
    return &m_rx[static_cast<std::size_t>(ddc)];
}

int Hl2Backend::ddcForSlice(int sliceId) const
{
    const auto* ids = m_ids.byUi(sliceId);
    return ids ? ids->ddcIndex : -1;
}

int Hl2Backend::ddcForPan(const QString& panId) const
{
    // An EMPTY pan id addresses the first receiver. Some seam callers omit it
    // for a single-pan radio, and refusing those would break controls that
    // worked before this became a multi-pan backend.
    if (panId.isEmpty())
        return m_rx.empty() ? -1 : 0;
    const auto* ids = m_ids.byPanId(panId);
    return ids ? ids->ddcIndex : -1;
}

void Hl2Backend::buildReceivers(int count)
{
    if (count < 1)
        count = 1;

    // STATE SURVIVES, DSP CHAINS DO NOT.
    //
    // The two have different lifetimes and conflating them is a bug in both
    // directions. A receiver's mode, passband, AGC and frequency are set by the
    // operator and by RadioModel's initial push, and some of that arrives BEFORE
    // a radio is connected — so wiping it here would silently discard, for
    // example, the mode the session is meant to come up in. The DSP chain, in
    // contrast, owns a WDSP channel from a shared pool and must be torn down and
    // rebuilt, or a reconnect leaks channel ids until the pool is exhausted.
    releaseReceiverDsps();
    const auto previous = m_rx;   // state only; every .dsp in here is now null
    // Whether there WAS state to carry, for callers that have to tell a rebuild
    // apart from a build. connectRadio()'s AGC seeding is the one that needs it:
    // "same radio reconnecting" and "same radio after tearDownReceivers()" are
    // indistinguishable by serial, and only the second must be re-seeded.
    m_rxCarriedState = !previous.empty();

    m_ids.reset(count);
    m_rx.assign(static_cast<std::size_t>(count), Receiver{});

    for (int i = 0; i < count; ++i) {
        Receiver& r = m_rx[static_cast<std::size_t>(i)];
        const std::size_t ui = static_cast<std::size_t>(i);
        if (ui < previous.size()) {
            r = previous[ui];        // this receiver existed; keep what it held
        } else if (!previous.empty()) {
            // A receiver that did not exist before inherits the FIRST one's
            // settings rather than construction defaults. Starting them on the
            // same frequency is deliberate: parked at 0 Hz they would draw
            // panadapters of DC and read as a hardware fault on first connect.
            r = previous.front();
            // RIT/XIT are that receiver's own, as on a Flex slice: a new
            // receiver starts with both off, as createPanadapter()'s does.
            r.ritOn = false;
            r.ritHz = 0;
            r.xitOn = false;
            r.xitHz = 0;
            r.ncoMovedForRit = false;
        }
        r.dsp = nullptr;             // never inherited; recreated below
        r.audioMuted = false;
        r.sMeter.reset();

        std::string err;
        if (!openReceiverDsp(i, &err)) {
            qCWarning(lcHl2) << "HL2: could not create receiver" << i << "—"
                             << QString::fromStdString(err);
        }
    }
    // The set is final; hand the sample path its copy. Once per rebuild rather
    // than once per receiver: an intermediate list would describe a set that
    // never actually ran.
    publishIoDsps();
    qCInfo(lcHl2) << "HL2: running" << count << "receiver(s)";
}

bool Hl2Backend::openReceiverDsp(int ddc, std::string* error)
{
    Receiver* r = rx(ddc);
    const auto* ids = m_ids.byDdc(ddc);
    if (!r || !ids) {
        if (error) *error = "no such receiver";
        return false;
    }

    // Created and wired HERE, recorded in m_rx at the END of this function, and
    // not handed to the sample path at all — the CALLER does that with
    // publishIoDsps(), once it has configured the chain. So a receiver is never
    // fed before its WDSP channel exists.
    auto* dsp = new Hl2RxDsp(nullptr);   // no parent: moveToThread refuses one
    dsp->moveToThread(m_ioThread);

    // Capture the UI number, not the DDC index: closing a receiver renumbers
    // the DDCs after it (the gateware streams numRx contiguous slots), while
    // the UI number never changes (Hl2ReceiverMap::remove).
    const int ui = ids->uiNumber;

    // Rule 6 holds by ordering: the DSP emits on m_ioThread, the thread that
    // emits linkDown, so no frame is delivered after disconnected(). A frame is
    // published only while its producer is still the receiver behind its UI
    // number: a queued frame outlives disconnect() and deleteLater(), and a
    // reopened receiver can take the same number. audioReady and meterUpdate
    // below apply the same check.
    connect(dsp, &Hl2RxDsp::spectrumReady, this,
            [this, ui, producer = QPointer<Hl2RxDsp>(dsp)](const std::vector<float>& bins,
                                                          const std::vector<float>& raw) {
        const auto* ids = m_ids.byUi(ui);
        const Receiver* receiver = ids ? rx(ids->ddcIndex) : nullptr;
        if (!producer || !receiver || receiver->dsp != producer.data()) {
            return;
        }
        // MicronSDR branch, build 925: the panadapter is the band scope's
        // (onMicronScopeFrame), not this FFT of the 48 kHz receiver.
        if (m_micron.load(std::memory_order_relaxed))
            return;
        if (ui >= 0 && ui < 4)
            ++m_specAccepted[static_cast<std::size_t>(ui)];   // build 762
        if ((m_ukKeyed || m_ukPost) && ids->ddcIndex == 0 && bins.size() >= 64) {
            const std::size_t e = static_cast<std::size_t>(   // the usable span
                static_cast<double>(bins.size()) * (1.0 - anan::kUsableSpanFraction) / 2.0);
            std::vector<float> mid(bins.begin() + static_cast<std::ptrdiff_t>(e),
                                   bins.end() - static_cast<std::ptrdiff_t>(e));
            const float mx = *std::max_element(mid.begin(), mid.end());
            const std::size_t k = mid.size() / 5;
            std::nth_element(mid.begin(), mid.begin() + static_cast<std::ptrdiff_t>(k), mid.end());
            const float o = static_cast<float>(m_dbRef.offsetDb());
            m_ukCur.panMax = std::max(m_ukCur.panMax, mx + o);
            m_ukCur.panFloor = std::max(m_ukCur.panFloor, mid[k] + o);
        }
        // ANAN-100D port (operator, 31.10: "after a transmission, humps on
        // the panadapter"): the unkey transient is neither drawn nor averaged
        // -- frames inside the guard are dropped, and the history once more
        // when it ends, so the first frame after it is a fresh observation.
        // ANAN-100D port: no unkey guard on the panadapter any more -- it
        // dropped frames and then the history (an interrupted FFT; operator
        // 31.10). Kept off; the S-meter's guard stays.
        if (false && !m_keyed && !m_radioPtt && m_sinceUnkey.isValid()) {
            if (m_sinceUnkey.elapsed() < kAnanUnkeyGuardMs) {
                m_ananPanGuardPending = true;
                return;
            }
            if (m_ananPanGuardPending) {
                m_ananPanGuardPending = false;
                dropAllPanHistory();
                return;
            }
        }
        const bool txOnAir = m_keyed || m_radioPtt;
        // Build 501: the DDC filter's roll-off as this radio shows it -- the
        // median level of each outer 1 % of the captured span (12 a side)
        // against the median of the middle half, receiver 1, receive only,
        // every 8th frame, logged once a minute. Read it on a band with even
        // noise across the span (no antenna, or a quiet band).
        if (ids->ddcIndex == 0 && !txOnAir && !m_ukPost && bins.size() >= 1024
            && ++m_edgeProfSkip >= 8) {
            m_edgeProfSkip = 0;
            const std::size_t nb = bins.size();
            auto med = [this, &bins](std::size_t from, std::size_t to) {
                m_edgeProfScratch.assign(bins.begin() + static_cast<std::ptrdiff_t>(from),
                                         bins.begin() + static_cast<std::ptrdiff_t>(to));
                auto mid = m_edgeProfScratch.begin()
                           + static_cast<std::ptrdiff_t>(m_edgeProfScratch.size() / 2);
                std::nth_element(m_edgeProfScratch.begin(), mid, m_edgeProfScratch.end());
                return static_cast<double>(*mid);
            };
            const double ref = med(nb / 4, nb - nb / 4);
            for (std::size_t k = 0; k < kEdgeProfSteps; ++k) {
                const std::size_t a = nb * k / 100, z = nb * (k + 1) / 100;
                m_edgeProfSum[k] += med(a, z) - ref;                                  // low edge
                m_edgeProfSum[kEdgeProfSteps + k] += med(nb - z, nb - a) - ref;      // high edge
            }
            ++m_edgeProfN;
            if (!m_edgeProfTimer.isValid())
                m_edgeProfTimer.start();
            if (m_edgeProfTimer.elapsed() >= 60000 && m_edgeProfN > 0) {
                QString lo, hi;
                for (std::size_t k = 0; k < kEdgeProfSteps; ++k) {
                    lo += QStringLiteral(" %1").arg(m_edgeProfSum[k] / m_edgeProfN, 0, 'f', 1);
                    hi += QStringLiteral(" %1").arg(m_edgeProfSum[kEdgeProfSteps + k] / m_edgeProfN, 0, 'f', 1);
                }
                qCInfo(lcHl2).noquote() << "ANAN pan edge profile, rate" << m_sampleRateHz
                    << "Hz, dB against the middle, per 1 % from the edge inwards: low" << lo
                    << "| high" << hi << "| frames" << m_edgeProfN;
                m_edgeProfSum.fill(0.0);
                m_edgeProfN = 0;
                m_edgeProfTimer.restart();
            }
        }
        // ANAN-100D port: the waterfall gets the frame BEFORE FFT averaging,
        // as same-observation coverage over the viewport (RadioModel fills in
        // the band edges), so no panadapter setting reaches it.
        const double off = m_dbRef.offsetDb();
        // ANAN-100D port: display zoom -- keep the centre (view / rate) of the
        // fftshifted bins; the pan reports the view as its bandwidth.
        const std::size_t n = bins.size();
        std::size_t keep = n;
        const double rate = static_cast<double>(m_sampleRateHz);
        if (rate > 0.0 && n >= 64) {
            const double frac = panViewHz(*receiver) / rate;
            if (frac < 0.999)
                keep = std::clamp<std::size_t>(
                    static_cast<std::size_t>(std::lround(static_cast<double>(n) * frac)),
                    std::size_t{32}, n);
        }
        // Build 209: the view may sit off the NCO (a pan drag inside the
        // captured band): crop at its offset. Bin k is (k - n/2) * rate / n
        // from the NCO -- frequency increases with the index here, as the
        // pan's axis does.
        std::size_t first = n / 2 - std::min(n / 2, keep / 2);
        if (rate > 0.0 && n >= 64) {
            const double offBins = viewOffsetHz(*receiver) * static_cast<double>(n) / rate;
            const double f = static_cast<double>(first) + std::round(offBins);
            first = static_cast<std::size_t>(std::clamp(f, 0.0, static_cast<double>(n - keep)));
        }
        // ANAN-100D port: always kOutBins points -- a bin count that changes
        // with every zoom step made the panadapter and waterfall restart --
        // peak-held when the view holds more bins, linear when fewer. dBFS ->
        // dBm through the shared reference (one AD9866 behind every DDC):
        // derived full scale (+3 dB) minus LNA gain, so the trace holds still
        // across gain changes.
        // Build 225: 4096 (was 1024) -- more than the panadapter's pixels;
        // the widget takes the mean power per pixel column.
        constexpr std::size_t kOutBins = 4096;
        // ANAN-100D port (operator, 06.11: "the drawn floor must sit on the
        // noise line, at any zoom and any panadapter width"): the trace is
        // the power in 500 Hz -- each bin, whose noise bandwidth is
        // 1.5 * rate / N (Hanning), referred to 500 Hz; a pixel holding
        // several bins takes their MEAN power (a peak of noise bins sits
        // above the noise). Plus the S-meter's calibration (Setup > Receive,
        // and the model's offset), not its ATT / LNA options: what reaches
        // the ADC, on the meter's calibrated scale. The noise line
        // (ananNoiseLineStep) is the same quantity, so the two coincide; a
        // steady carrier reads its power when a pixel spans about 500 Hz,
        // higher on narrower bins (the price of a noise-true display).
        // Build 357: less the RX Gain of the transverter in front of this
        // receiver -- the level at the transverter's antenna socket.
        // Build 1018: plus the ruler options of Appearance > Panadapter (0
        // by default). A point's noise bandwidth: a Hanning bin's, or, when a
        // point is the mean of several bins, the point's own width.
        const double viewHzNow = (rate > 0.0 && n > 0)
            ? static_cast<double>(keep) * rate / static_cast<double>(n) : 0.0;
        const double pointEnbwHz = (rate > 0.0 && n > 0)
            ? std::max(1.5 * rate / static_cast<double>(n), viewHzNow / static_cast<double>(kOutBins)) : 0.0;
        const double rulerDb = ananPanRulerDb(ids->ddcIndex, pointEnbwHz, viewHzNow);
        const double panShift = ananRbwTo500HzDb(rate, n) + ananDisplayCalDb()
                              - ananXvtrRxGainDb(ids->ddcIndex) + rulerDb;
        const double dispOff = off + panShift;
        if (ids->ddcIndex < 2)
            anan::AnanUiState::instance().panShiftDb[ids->ddcIndex] = panShift;
        // Build 308 (CPU): dB -> power for the mean-power bins as one float
        // exp (std::pow in double was ~4x the cost; up to 63 k bins a frame
        // for the waterfall row at 64 k FFT points, per receiver, on the GUI
        // thread that also carries the receiver audio).
        const auto dbToPower = [](float db) {
            return std::exp(0.23025850929940458f * db);   // 10^(db / 10)
        };
        auto resample = [&](const std::vector<float>& src) {
            std::vector<float> out(kOutBins);
            if (keep == kOutBins) {
                for (std::size_t i = 0; i < keep; ++i)
                    out[i] = static_cast<float>(src[first + i] + dispOff);
            } else if (keep > kOutBins) {
                for (std::size_t o = 0; o < kOutBins; ++o) {
                    const std::size_t b0 = first + o * keep / kOutBins;
                    const std::size_t b1 = std::max(b0 + 1, first + (o + 1) * keep / kOutBins);
                    double sum = 0.0;
                    for (std::size_t b = b0; b < b1; ++b)
                        sum += static_cast<double>(dbToPower(src[b]));   // build 308
                    out[o] = static_cast<float>(10.0 * std::log10(sum / static_cast<double>(b1 - b0) + 1e-30)
                                                + dispOff);
                }
            } else {
                for (std::size_t o = 0; o < kOutBins; ++o) {
                    const double x = (static_cast<double>(o) + 0.5) * keep / kOutBins - 0.5;
                    const double xc = std::clamp(x, 0.0, static_cast<double>(keep - 1));
                    const std::size_t i0 = static_cast<std::size_t>(xc);
                    const std::size_t i1 = std::min(i0 + 1, keep - 1);
                    const double t = xc - static_cast<double>(i0);
                    out[o] = static_cast<float>((1.0 - t) * src[first + i0]
                                                + t * src[first + i1] + dispOff);
                }
            }
            return out;
        };
        // Build 210 (operator: "in zoom the panadapter has margin, the
        // waterfall has none -- let it take every available bin"): the
        // waterfall row is the WHOLE captured band (the drag's 96 % of the
        // rate) with its true RF bounds, not the viewport. The widget draws
        // the viewport from it and keeps the rest (its supplemental row, as
        // for a Flex tile), so a pan drag in zoom finds the waterfall already
        // there. At most kWfMaxBins, mean power per output bin; fewer FFT
        // bins than that go out as they are.
        SpectrumCoverage wf;
        // Build 379: the row is made from the waterfall's own average of the
        // frames when that is on (Display > WF Average), else from the frame.
        const std::vector<float>& wfRaw =
            waterfallSource(ids->ddcIndex, raw, receiver->ncoHz, rate, txOnAir);
        if (wfRaw.size() == n && rate > 0.0 && n >= 64) {
            constexpr std::size_t kWfMaxBins = 8192;
            constexpr double kWfSpanFraction = 0.96;
            const std::size_t wKeep = std::min<std::size_t>(
                n, static_cast<std::size_t>(std::lround(static_cast<double>(n) * kWfSpanFraction)) & ~std::size_t{1});
            const std::size_t wFirst = n / 2 - wKeep / 2;
            const std::size_t outN = std::min(wKeep, kWfMaxBins);
            std::vector<float> row(outN);
            for (std::size_t o = 0; o < outN; ++o) {
                const std::size_t b0 = wFirst + o * wKeep / outN;
                const std::size_t b1 = std::max(b0 + 1, wFirst + (o + 1) * wKeep / outN);
                if (b1 == b0 + 1) {
                    row[o] = static_cast<float>(wfRaw[b0] + dispOff);
                    continue;
                }
                double sum = 0.0;
                for (std::size_t b = b0; b < b1; ++b)
                    sum += static_cast<double>(dbToPower(wfRaw[b]));   // build 308
                row[o] = static_cast<float>(10.0 * std::log10(sum / static_cast<double>(b1 - b0) + 1e-30)
                                            + dispOff);
            }
            // Bin k sits (k - n/2) * rate / n from the NCO.
            const double binHz = rate / static_cast<double>(n);
            const double lowHz = receiver->ncoHz
                + (static_cast<double>(wFirst) - static_cast<double>(n / 2)) * binHz;
            wf.bins = floatBytes(row);
            wf.lowMhz = lowHz / 1.0e6;
            wf.highMhz = (lowHz + static_cast<double>(wKeep) * binHz) / 1.0e6;
            // Build 992 (operator, 05.12: "apply these waterfall techniques
            // to the ANAN branch too"): the Micron's rows (builds 988 / 989,
            // MicronSDR's Panarama) for the ANAN / HL2. The row goes on past
            // the captured band with synthetic noise of the band's own
            // statistics up to the view's centre +-2 views, and carries
            // MicronSDR's noise strip -- here put in FRONT of it (5 % of the
            // row, below its low edge), so no captured bin is given up. On
            // the row's own grid; 16384 points at most (the extension is
            // shortened, never the captured band). After a drag past the
            // captured band or a retune the older rows show noise there, and
            // where no row reaches the panadapter repeats the strip.
            if (wf.valid()) {
                const int slot = std::clamp(ids->ddcIndex, 0, 3);
                if (!txOnAir)   // the model is the receiver's noise, not an over's
                    wfNoiseUpdate(slot, row);
                if (m_wfNoiseOk[slot]) {
                    const double rowBinHz = static_cast<double>(wKeep) * binHz / static_cast<double>(outN);
                    const double rowHighHz = lowHz + static_cast<double>(outN) * rowBinHz;
                    const double vC = panCenterHz(*receiver);
                    const double vW = panViewHz(*receiver);
                    double addLo = 0.0, addHi = 0.0;
                    if (vC - 2.0 * vW < lowHz)
                        addLo = std::ceil((lowHz - (vC - 2.0 * vW)) / rowBinHz);
                    if (vC + 2.0 * vW > rowHighHz)
                        addHi = std::ceil((vC + 2.0 * vW - rowHighHz) / rowBinHz);
                    constexpr double kMaxRowPoints = 16384.0;
                    const double frac = anan::kMicronWfNoiseStripFrac;
                    const double room = std::max(0.0, kMaxRowPoints * (1.0 - frac) - static_cast<double>(outN));
                    if (addLo + addHi > room) {
                        const double k = room / (addLo + addHi);
                        addLo = std::floor(addLo * k);
                        addHi = std::floor(addHi * k);
                    }
                    double strip = std::ceil((static_cast<double>(outN) + addLo + addHi) * frac / (1.0 - frac));
                    // Not below 0 Hz: the left part shortened first.
                    const double maxLeft = std::floor((lowHz - rowBinHz) / rowBinHz);
                    if (strip + addLo > maxLeft) {
                        addLo = std::max(0.0, maxLeft - strip);
                        if (strip > maxLeft)
                            strip = 0.0;   // no room for the strip: none
                    }
                    const auto nLo = static_cast<std::size_t>(strip + addLo);
                    const auto nHi = static_cast<std::size_t>(addHi);
                    std::vector<float> ext;
                    ext.reserve(nLo + outN + nHi);
                    for (std::size_t i = 0; i < nLo; ++i)
                        ext.push_back(wfNoiseSample(slot));
                    ext.insert(ext.end(), row.begin(), row.end());
                    for (std::size_t i = 0; i < nHi; ++i)
                        ext.push_back(wfNoiseSample(slot));
                    const double extLowHz = lowHz - static_cast<double>(nLo) * rowBinHz;
                    wf.bins = floatBytes(ext);
                    wf.lowMhz = extLowHz / 1.0e6;
                    wf.highMhz = (extLowHz + static_cast<double>(ext.size()) * rowBinHz) / 1.0e6;
                }
            }
            if (!wf.valid())
                wf = SpectrumCoverage();
        }
        const std::vector<float> dbm = resample(bins);
        // ANAN fork build 1044: while transmitting the step only marks the
        // over for the hold after it (1042 never saw the over here: this
        // call was skipped while transmitting) and, in DUP, gives the line
        // the over's own value.
        if (ids->ddcIndex < 2 && txOnAir && bins.size() == n) {
            const auto [tlo, thi] = producer->unsettledBins();
            ananNoiseLineStep(ids->ddcIndex, bins, rate, first, keep, tlo, thi, nullptr);
        }
        // Build 298: the floor from the spectrum as drawn (after the FFT
        // average), as MicronSDR takes it from its smoothed spectrum.
        if (ids->ddcIndex < 2 && !txOnAir && bins.size() == n) {
            // Build 335: only bins whose average has built up.
            const auto [ulo, uhi] = producer->unsettledBins();
            ananNoiseLineStep(ids->ddcIndex, bins, rate, first, keep, ulo, uhi,
                              raw.size() == n ? &raw : nullptr);
            panMoveDiagFrame(ids->ddcIndex, bins, first, keep, dispOff, ulo, uhi);   // build 359
            // Build 363: the same range, as a part of the view, for whatever
            // the widget computes from the trace (its Auto Floor).
            auto& uiState = anan::AnanUiState::instance();
            const double k = static_cast<double>(std::max<std::size_t>(keep, 1));
            const double a = std::clamp((static_cast<double>(ulo) - static_cast<double>(first)) / k, 0.0, 1.0);
            const double b = std::clamp((static_cast<double>(uhi) - static_cast<double>(first)) / k, 0.0, 1.0);
            uiState.unsettledViewLo[ids->ddcIndex] = uhi > ulo ? a : 0.0;
            uiState.unsettledViewHi[ids->ddcIndex] = uhi > ulo ? b : 0.0;
            uiState.unsettledViewAtMs[ids->ddcIndex] = QDateTime::currentMSecsSinceEpoch();
        }
        emit spectrumFrameReady(ui, floatBytes(dbm), wf);
    });

    // ANAN-100D port: codec feed on the I/O thread (see ananIoCodecAudio).
    connect(dsp, &Hl2RxDsp::audioReady, m_metis,
            [this, key = static_cast<const void*>(dsp)](const std::vector<float>& pcm) {
        ananIoCodecAudio(key, pcm);
    }, Qt::DirectConnection);
    // Build 513: the sub receiver's audio -- its own stream to each of the
    // three mixers (the codec's here, the old GUI-thread one and the audio
    // thread's below), where it has its own fader and balance. Its block is
    // emitted just ahead of the receiver's, so each mixer only queues it.
    connect(dsp, &Hl2RxDsp::subAudioReady, m_metis,
            [this, key = static_cast<const void*>(dsp)](const std::vector<float>& pcm) {
        ananIoCodecAudio(key, pcm, true);
    }, Qt::DirectConnection);
    connect(dsp, &Hl2RxDsp::subAudioReady, this,
            [this, ui, producer = QPointer<Hl2RxDsp>(dsp)](const std::vector<float>& pcm) {
        const auto* ids = m_ids.byUi(ui);
        const Receiver* receiver = ids ? rx(ids->ddcIndex) : nullptr;
        if (!producer || !receiver || receiver->dsp != producer.data())
            return;
        if (!m_audioThreadActive)
            mixSubAudio(ui, pcm);   // the old path, by setting
    });
    connect(dsp, &Hl2RxDsp::audioReady, this,
            [this, ui, producer = QPointer<Hl2RxDsp>(dsp)](const std::vector<float>& pcm) {
        const auto* ids = m_ids.byUi(ui);
        const Receiver* receiver = ids ? rx(ids->ddcIndex) : nullptr;
        if (!producer || !receiver || receiver->dsp != producer.data()) {
            return;
        }
        // THIS SLICE's audio, before the mixer touches it. Per-slice consumers
        // (a TCI receiver channel, a decoder) need one slice's audio and cannot
        // un-mix the speaker sum. Pre-mute and pre-gain on purpose — see the
        // signal's comment: muting a slice must not stop WSJT-X decoding on it.
        //
        // Emitted even while keyed. The mixer drops keyed audio for the speaker
        // (we hear our own transmitter), but a per-slice consumer decides that
        // for itself, and the TX path already mutes the demodulator.
        if (!publishLegacySliceAudio(ids->uiNumber, floatBytes(pcm))) {
            return; // malformed PCM must not enter the stateful speaker mixer
        }
        // Build 373: the loudspeaker mix is not made here any more -- see the
        // connection to m_audioMixer below. This thread keeps the per-slice
        // feed above (TCI, decoders), which may run late without being heard.
        if (!m_audioThreadActive)
            mixReceiverAudio(ids->ddcIndex, pcm);   // the old path, by setting
    });
    // ANAN fork build 373: the loudspeaker path. From the I/O thread to the
    // audio thread, not through this (the GUI) thread: the mixer is the
    // context object, so the lambda runs on its thread.
    if (m_audioThreadActive) {
        connect(dsp, &Hl2RxDsp::audioReady, m_audioMixer,
                [mixer = m_audioMixer, key = static_cast<const void*>(dsp)](const std::vector<float>& pcm) {
            mixer->receiverAudio(key, pcm);
        });
        // Build 592: the hold, queued in order with the blocks (same sender
        // thread, same receiver): the receiver's NNR / DFNR freeze across it.
        connect(dsp, &Hl2RxDsp::audioHoldChanged, m_audioMixer,
                [mixer = m_audioMixer, key = static_cast<const void*>(dsp)](bool held) {
            mixer->receiverHold(key, held);
        });
        connect(dsp, &Hl2RxDsp::subAudioReady, m_audioMixer,   // build 513
                [mixer = m_audioMixer, key = static_cast<const void*>(dsp)](const std::vector<float>& pcm) {
            mixer->subAudio(key, pcm);
        });
    }

    connect(dsp, &Hl2RxDsp::meterUpdate, this,
            [this, ui, producer = QPointer<Hl2RxDsp>(dsp)](float dbfs) {
        const auto* ids = m_ids.byUi(ui);
        Receiver* r = ids ? rx(ids->ddcIndex) : nullptr;
        if (!producer || !r || r->dsp != producer.data()) {
            return;
        }
        // Same reference as the spectrum -- a meter that moved on a gain
        // change while the trace stayed put would be its own kind of lie.
        // Setup > Receive S-meter options (correction, ATT, LNA), on the
        // attenuator of the ADC this receiver listens to; the LNA gain only
        // while the LNA is on (as pushed to the radio).
        const int smRx = std::clamp(ids->ddcIndex, 0, 1);
        const int smAtt = std::max(0, m_ananAdcAttPushed[std::clamp(m_ananAdc[smRx], 0, 1)]);
        // The model's front end against the ANAN-100D the reference was set
        // on (Thetis RXMeterCalbrationOffsetDefaults: 0.98 dB for the 100D).
        const double modelDb = ananTraits().rxMeterOffsetDb
                             - anan::modelTraits(anan::AnanModel::Anan100D).rxMeterOffsetDb;
        m_ananSMeterRaw[smRx] = m_dbRef.toDbm(dbfs) + modelDb;   // for the noise-floor check
        const double dbm = m_dbRef.toDbm(dbfs) + modelDb
                         + anan::AnanUiState::instance().sMeterOffsetDb(smAtt, m_ananLnaPushed == 1)
                         - ananXvtrRxGainDb(ids->ddcIndex);   // build 357
        if ((m_ukKeyed || m_ukPost) && ids->ddcIndex == 0)
            m_ukCur.sMeter = std::max(m_ukCur.sMeter, static_cast<float>(dbm));

        // ANAN-100D port (operator, 31.10: "after a transmission the S-meter
        // jumps off scale"): while keyed the receiver hears our own
        // transmitter, and its level is still in the meter's pipeline when the
        // needle goes back to receive. No receive level while keyed and for
        // 300 ms after; the smoother starts afresh.
        // Full duplex: the meter runs through the over and hears our own
        // transmitter; its average then falls for ~1 s. Shown again once it
        // is back within 6 dB of the level before the over (at most 2 s).
        const std::size_t mi = static_cast<std::size_t>(std::clamp(ids->ddcIndex, 0, 3));
        {
            auto& h = m_smHist[mi];
            const qint64 now = m_smClock.isValid() ? m_smClock.elapsed() : (m_smClock.start(), 0);
            if (!m_keyed && !m_radioPtt) {
                h.emplace_back(now, dbm);
                while (!h.empty() && h.front().first < now - 600)
                    h.pop_front();
            }
        }
        // Build 1169: a receiver heard through the over (Auto Mute off for
        // it -- with the transmitter shared, e.g. FTX's overs on another
        // band) is not our transmitter's: its meter keeps running.
        if ((m_keyed || m_radioPtt) && !m_smAudibleOnTx[mi]) {
            r->sMeter.reset();
            m_smTrace[mi].startMs = -1;
            return;
        }
        // After the over the DSP publishes again only once the over has left
        // its chain, with the meter put back at its pre-over reading.

        // Detector (Setup > Receive, S-meter): Peak (Thetis "Signal") or
        // Average ("Sig Avg"); a change starts the needle afresh.
        {
            const bool peak = anan::AnanUiState::instance().sMeterPeak;
            if (producer->sMeterPeak() != peak) {
                producer->setSMeterPeak(peak);
                r->sMeter.reset();
                qCInfo(lcHl2) << "ANAN S-meter detector RX" << (mi + 1) << (peak ? "peak" : "average");
            }
        }

        // Smooth EVERY sample, publish only on the tick -- SMeterSmoother,
        // per receiver so a strong signal on one does not drive another's
        // needle.
        const auto out = r->sMeter.feed(dbm);
        if (out)
            emit meterUpdate(sliceMeterName(ui), *out);

        // Rise trace: what the meter does after a signal appears.
        {
            auto& tr = m_smTrace[mi];
            const qint64 now = m_smClock.elapsed();
            if (tr.startMs < 0) {
                double lo = dbm;
                for (const auto& p : m_smHist[mi])
                    lo = std::min(lo, p.second);
                if (dbm > lo + 15.0 && now - tr.lastEndMs > 10000) {
                    tr.startMs = now;
                    tr.base = lo;
                    tr.readings = 0;
                    tr.line.clear();
                }
            }
            if (tr.startMs >= 0) {
                ++tr.readings;
                if (out)
                    tr.line += QStringLiteral(" %1:%2/%3").arg(now - tr.startMs)
                                   .arg(dbm, 0, 'f', 0).arg(*out, 0, 'f', 0);
                if (now - tr.startMs >= 1200) {
                    qCInfo(lcHl2).noquote() << QStringLiteral(
                        "ANAN S-meter rise RX%1 (%2, from %3 dBm, %4 readings in %5 ms; ms:wdsp/published):%6")
                        .arg(mi + 1).arg(producer->sMeterPeak() ? QStringLiteral("peak") : QStringLiteral("average"))
                        .arg(tr.base, 0, 'f', 0).arg(tr.readings).arg(now - tr.startMs).arg(tr.line);
                    tr.lastEndMs = now;
                    tr.startMs = -1;
                }
            }
        }
    });

    // Build 472: the SPLIT VFO's S-meter -- the same reference and Setup
    // corrections as this receiver's (it hears the same ADC through the same
    // DDC), its own ballistics, published as the level of slice splitUiOf(ui).
    connect(dsp, &Hl2RxDsp::subMeterUpdate, this,
            [this, ui, producer = QPointer<Hl2RxDsp>(dsp)](float dbfs) {
        const auto* ids = m_ids.byUi(ui);
        Receiver* r = ids ? rx(ids->ddcIndex) : nullptr;
        SplitVfo* sp = splitOfOwner(ui);
        if (!producer || !r || r->dsp != producer.data() || !sp)
            return;
        if (m_keyed || m_radioPtt) {
            sp->sMeter.reset();
            return;
        }
        const int smRx = std::clamp(ids->ddcIndex, 0, 1);
        const int smAtt = std::max(0, m_ananAdcAttPushed[std::clamp(m_ananAdc[smRx], 0, 1)]);
        const double modelDb = ananTraits().rxMeterOffsetDb
                             - anan::modelTraits(anan::AnanModel::Anan100D).rxMeterOffsetDb;
        const double dbm = m_dbRef.toDbm(dbfs) + modelDb
                         + anan::AnanUiState::instance().sMeterOffsetDb(smAtt, m_ananLnaPushed == 1)
                         - ananXvtrRxGainDb(ids->ddcIndex);
        if (const auto out = sp->sMeter.feed(dbm))
            emit meterUpdate(sliceMeterName(splitUiOf(ui)), *out);
    });

    // ANAN fork build 590: the NR2 gain of this receiver, for the NR GAIN
    // strip (RadioModel::ananNr2Gain). Not a MeterModel meter.
    connect(dsp, &Hl2RxDsp::nr2GainUpdate, this,
            [this, ui, producer = QPointer<Hl2RxDsp>(dsp)](float gain) {
        const auto* ids = m_ids.byUi(ui);
        const Receiver* r = ids ? rx(ids->ddcIndex) : nullptr;
        if (!producer || !r || r->dsp != producer.data())
            return;
        emit meterUpdate(QStringLiteral("ANAN:NR2GAIN%1").arg(ui), gain);
    });

    // The name the lambda above publishes under has to EXIST as a definition or
    // MeterModel has nowhere to put the value. Declared here rather than in
    // defineMeters() because this runs once per receiver, at both connect and
    // add, so the catalogue describes the receivers that are actually running.
    // A no-op for receiver 0, whose meter defineMeters() owns.
    defineSliceLevelMeter(ui);

    // Recorded, not published. m_rx is this thread's, so this is a plain store;
    // the sample path sees nothing until the caller calls publishIoDsps().
    r->dsp = dsp;
    r->binauralDsp = nullptr;   // build 307: a new DSP gets the BIN state again
    // ANAN port: a DRM decoder running on this receiver follows it to the new
    // chain (rate change, rebuild).
    if (r->drm)
        attachDrm(*r);
    return true;
}

int Hl2Backend::receiverCeiling() const
{
    if (m_micron.load(std::memory_order_relaxed))
        return 1;   // MicronSDR branch, build 921: one receiver (RX0) for now
    // Two independent limits and the smaller wins. Neither may be assumed: the
    // shipping gateware reports 4 at discovery byte 0x13 and the skimmer builds
    // report 9-12, while the link budget depends on the span the operator is
    // currently running.
    MetisClient::Params p;
    p.numRx = kMaxReceivers;
    p.boardMaxRx = m_boardMaxRx;
    const int board = MetisClient::effectiveNumRx(p);
    return std::min(board, ananReceiversAtRate(m_sampleRateHz, board));
}

void Hl2Backend::announceReceiverCeilingRevision()
{
    // Disconnected, the ceiling reported by capabilities() is not receiverCeiling()
    // at all (it falls back to the receiver count), and the connect/disconnect
    // edges already republish capabilities on their own. Nothing to announce.
    if (!m_connected)
        return;
    if (m_ceilingAnnouncer.shouldAnnounce(receiverCeiling()))
        emit capabilitiesChanged();
}

bool Hl2Backend::createPanadapter()
{
    // The operator is reshaping the set; a tail the last replay kept is theirs
    // to rebuild, not to have resurrected.
    m_replayUnreopened.clear();
    // A new receiver starts where the first one is, so its pan is not of DC.
    Receiver seed;
    if (!m_rx.empty()) {
        const Receiver& first = m_rx.front();
        seed.sliceFreqHz = first.sliceFreqHz;
        seed.ncoHz = first.ncoHz;
        seed.mode = first.mode;
        seed.filterLowHz = first.filterLowHz;
        seed.filterHighHz = first.filterHighHz;
    }
    return addReceiver(seed);
}

bool Hl2Backend::addReceiver(const Receiver& requested)
{
    if (!m_connected) {
        qCWarning(lcHl2) << "HL2: cannot add a receiver before the radio is connected";
        return false;
    }
    const int running = m_ids.size();
    const int ceiling = receiverCeiling();
    if (running >= ceiling) {
        // Say WHICH limit was hit. "Limit reached" on a 4-receiver board that is
        // only allowed 3 because the operator zoomed out to 384 kHz is the kind
        // of message that sends someone hunting for a hardware fault.
        qCWarning(lcHl2).nospace()
            << "HL2: cannot add a receiver — running " << running << " of " << ceiling
            << " (board reports " << (m_boardMaxRx > 0 ? QString::number(m_boardMaxRx)
                                                       : QStringLiteral("unknown"))
            << ", link budget allows " << ananReceiversAtRate(m_sampleRateHz, kMaxReceivers)
            << " at " << m_sampleRateHz / 1000 << " kHz)";
        return false;
    }

    const int ddc = m_ids.append();

    Receiver seed = requested;
    // AGC is flat: every receiver runs the first one's (seedReceiverAgc).
    if (!m_rx.empty()) {
        const Receiver& first = m_rx.front();
        seed.agcMode = first.agcMode;
        seed.agcModeBeforeDigital = first.agcModeBeforeDigital;
        seed.agcThresholdDb = first.agcThresholdDb;
        // A data mode runs AGC off over the held mode, as a mode click does.
        followModeAgc(seed, first.mode, digiAgcMode());
    }
    // The AGC-off level is this receiver's own: the one remembered for its
    // index, else the default. It is not copied from the first receiver.
    if (const int level = rememberedAgcOffLevel(ddc); level >= 0)
        seed.agcOffLevel = level;
    m_rx.push_back(seed);

    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, "setReceiverCount", Qt::QueuedConnection,
            Q_ARG(int, static_cast<int>(m_rx.size())));
    }

    std::string err;
    if (!openReceiverDsp(ddc, &err)) {
        qCWarning(lcHl2) << "HL2: receiver" << ddc << "could not be created —"
                         << QString::fromStdString(err);
        m_rx.pop_back();   // never published, so nothing to withdraw
        m_ids.remove(ddc);
        if (m_metis) {
            QMetaObject::invokeMethod(m_metis, "setReceiverCount", Qt::QueuedConnection,
                Q_ARG(int, static_cast<int>(m_rx.size())));
        }
        return false;
    }

    const Hl2ReceiverIds* const opened = m_ids.byDdc(ddc);

    // TCI and layout callers discover the new receiver before this call returns.
    emitPanState(ddc);
    emitSliceState(ddc);
    if (opened) {
        // Build 243 (operator, 10.11: "[+] works once, then stays grey"):
        // the upper limit is the widest rate, not the current one -- the
        // widget enables [+] only below it.
        emit panBandwidthLimitsChanged(
            opened->panId,
            ananMinViewHz() / 1.0e6,   // build 226: the zoom's real floor (setPanBandwidth)
            static_cast<double>(widestRateForReceiversHz()) / 1.0e6);
        emit panRfGainInfoChanged(opened->panId, gainMinDb(), gainMaxDb(),
                                  kLnaGainStepDb);
        // EFFECTIVE, not baseline: a pan created while an automatic control is
        // holding gain down must come up showing the same number as its
        // siblings, not the operator's untouched baseline (Hl2GainSplit.h).
        emit panRfGainChanged(opened->panId, lnaEffectiveDb());
    }
    // A new receiver can change whether the set spans bands.
    applyBandFilter("add receiver");
    publishWideState();

    startReceiverDspBuild(opened ? opened->uiNumber : -1);
    notifyOperatingStateChanged();
    return true;
}

void Hl2Backend::startReceiverDspBuild(int uiNumber)
{
    ananUnkeyEvent(QStringLiteral("receiver DSP rebuild"));
    const Hl2ReceiverIds* const ids = m_ids.byUi(uiNumber);
    Receiver* const r = ids ? rx(ids->ddcIndex) : nullptr;
    if (!r || !r->dsp) {
        qCWarning(lcHl2) << "HL2: no receiver behind UI" << uiNumber
                         << "to build a DSP chain for";
        return;
    }

    Hl2RxDsp::Config config;
    config.inputSampleRateHz = m_rateLedger.committed();
    config.fftSize = spectrumFftSizeFor(r->zoomViewHz, config.inputSampleRateHz);   // build 230
    config.audioSampleRateHz = 24000;   // AudioEngine's native RX rate
    config.mode = modeFromString(r->mode);
    std::tie(config.filterLowHz, config.filterHighHz) = dspFilterHz(*r);
    config.agcMode = wdspAgcMode(r->agcMode);
    config.maximumAgcGainDb = agcCeilingFor(*r);

    // Rate reconciliation must leave this DSP alone until its own build completes.
    r->dspBuildInFlight = true;

    // A UI number can be recycled during any of the queued hops.
    const quint64 generation = ++m_nextDspBuildGeneration;
    r->dspBuildGeneration = generation;

    Hl2RxDsp* const dsp = r->dsp;
    MetisClient* const metis = m_metis;

    if (!metis || !m_dspBuildContext || !m_ioThread || !m_ioThread->isRunning()
        || QThread::currentThread() == m_ioThread) {
        // NO THREADS TO SPLIT ACROSS. Before the I/O thread starts, after it is
        // joined, or called from it — the same four conditions publishIoDspList()
        // tests, and for the same reason: a queued hop into a dead event loop
        // never arrives and one into your own deadlocks. Build inline instead of
        // leaving a receiver with no chain. Nothing is streaming in any of these.
        std::string error;
        const bool ok = dsp->configure(config, &error);
        finishReceiverDspBuild(uiNumber, generation, ok,
                               ok ? dsp->wdspChannelId() : -1,
                               config.inputSampleRateHz, error);
        return;
    }

    QMetaObject::invokeMethod(dsp, [this, metis, dsp, config, uiNumber, generation] {
        // Mirror control changes during the build; installation replays them.
        dsp->beginRebuild(config);
        const WdspChannel::NoiseBlanker nbKind = dsp->noiseBlankerKind();
        const int nbLevel = dsp->noiseBlankerLevel();
        const WdspChannel::NoiseBlankerFill nbFill = dsp->noiseBlankerFill();
        QPointer<Hl2RxDsp> guard(dsp);

        QMetaObject::invokeMethod(m_dspBuildContext, [this, metis, guard, config,
                                                      uiNumber, generation,
                                                      nbKind, nbLevel, nbFill] {
            Hl2RxDsp::RebuildResult built =
                Hl2RxDsp::buildChannel(config, nbKind, nbLevel, nbFill);

            QMetaObject::invokeMethod(metis, [this, guard, config, uiNumber,
                                              generation,
                                              b = std::move(built)]() mutable {
                bool ok = false;
                int channelId = -1;
                std::string error = b.error;
                // Check QPointer on the I/O thread that owns and deletes the DSP.
                if (!guard) {
                    error = "the receiver was closed while its chain was building";
                } else {
                    ok = guard->installRebuiltChannel(std::move(b));
                    channelId = guard->wdspChannelId();
                }

                QMetaObject::invokeMethod(this, [this, uiNumber, generation, ok,
                                                 channelId,
                                                 rate = config.inputSampleRateHz,
                                                 error] {
                    finishReceiverDspBuild(uiNumber, generation, ok, channelId,
                                           rate, error);
                }, Qt::QueuedConnection);
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void Hl2Backend::finishReceiverDspBuild(int uiNumber, quint64 generation, bool ok,
                                        int channelId, int builtRateHz,
                                        const std::string& error)
{
    const Hl2ReceiverIds* ids = m_ids.byUi(uiNumber);
    Receiver* r = ids ? rx(ids->ddcIndex) : nullptr;
    if (!r) {
        // Closed while it built, and nothing has taken its number yet.
        // installRebuiltChannel() was never reached (the QPointer was already
        // null) or the chain it installed is already queued for deletion on the
        // I/O thread — either way there is nothing here to finish and nothing to
        // withdraw.
        qCInfo(lcHl2) << "HL2: receiver UI" << uiNumber
                      << "was closed before its DSP chain finished building";
        return;
    }
    if (r->dspBuildGeneration != generation) {
        qCInfo(lcHl2) << "HL2: discarding a DSP build completion for UI" << uiNumber
                      << "generation" << generation
                      << "— the DSP owning that build has retired"
                      << "(the receiver holding it now is on generation"
                      << r->dspBuildGeneration << ")";
        return;
    }
    const int ddc = ids->ddcIndex;
    r->dspBuildInFlight = false;
    r->dspBuildGeneration = 0;

    if (!ok) {
        qCWarning(lcHl2) << "HL2: receiver" << ddc << "DSP failed —"
                         << QString::fromStdString(error);
        const QString removedPanId = ids->panId;
        const int removedUi = ids->uiNumber;
        // Retire the published meter before the DSP and UI identities disappear.
        withdrawSliceLevelMeter(removedUi);
        Hl2RxDsp* const doomed = r->dsp;
        r->dsp = nullptr;
        // WITHDRAW, THEN DESTROY. publishIoDspList() blocks until the I/O thread
        // has taken the list, so by the time the deletion below is posted the
        // fan-out has already stopped feeding this chain. This is the one
        // blocking hop left on this path, it is on the failure path only, and it
        // is the same ordering removePanadapter() documents at length.
        withdrawIoDsps();
        if (doomed) {
            doomed->disconnect(this);
            doomed->deleteLater();
        }
        // The announced slice can be selected before its build fails.
        const bool txWasHere = (m_txDdc == ddc);
        const bool activeWasHere = (m_activeDdc == ddc);
        if (txWasHere) {
            qCInfo(lcHl2) << "HL2: transmit moves from DDC" << ddc
                          << "to 0 — its receiver's DSP chain failed to build";
        }
        m_txDdc = txWasHere ? 0 : hl2RoleAfterRemove(m_txDdc, ddc);
        m_activeDdc = activeWasHere ? 0 : hl2RoleAfterRemove(m_activeDdc, ddc);
        m_rx.erase(m_rx.begin() + ddc);
        m_ids.remove(ddc);        // renumbers DDC indices; UI numbers are untouched
        m_mixPending.clear();     // the per-receiver queues describe the old set
        for (auto& q : m_mixPendingSub)   // build 513
            q.clear();
        m_mixAccum.clear();
        if (m_metis) {
            QMetaObject::invokeMethod(m_metis, "setReceiverCount", Qt::QueuedConnection,
                Q_ARG(int, static_cast<int>(m_rx.size())));
        }
        publishIoDsps();
        if (txWasHere) {
            retuneReceiver(m_txDdc);
        }
        emit sliceLifecycleFailed(QStringLiteral("create"), removedUi,
                                  QString::fromStdString(error));
        if (SplitVfo* sp = splitOfOwner(removedUi)) {   // build 470
            *sp = {};
            emit sliceRemoved(splitUiOf(removedUi));
            withdrawSliceLevelMeter(splitUiOf(removedUi));   // build 472
        }
        emit sliceRemoved(removedUi);
        emit panRemoved(removedPanId);
        applyBandFilter("receiver DSP build failed");
        publishWideState();
        if (txWasHere || activeWasHere) {
            emitAllSliceState();
        }
        return;
    }

    // What this chain was actually built for, so a rate change that commits
    // while it was being opened can tell that it still needs rebuilding.
    r->configuredRateHz = builtRateHz;

    if (auto* mutableIds = m_ids.mutableByDdc(ddc)) {
        mutableIds->dspChannel = channelId;
        mutableIds->analyzerId = mutableIds->uiNumber;
    }

    // Put the NCO where this receiver's state says it should be. setReceiverCount
    // starts a new receiver on RX1's frequency, which is only right if nothing
    // moved it since.
    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, "setRxFrequencyHz", Qt::QueuedConnection,
            Q_ARG(int, ddc),
            Q_ARG(std::uint32_t, ncoCommandHz(r->ncoHz)));
    }
    QMetaObject::invokeMethod(r->dsp, "setShift", Qt::QueuedConnection,
        Q_ARG(double, rxShiftHz(*r)));
    // Notches are radio-wide, so a receiver that appears after them has to be
    // brought up to date. Otherwise adding a second panadapter gives you one
    // receiver with the interferer notched out and one without.
    seedNotches(*r);
    // Per-receiver, so a new panadapter starts from ITS OWN state rather than
    // inheriting RX1's — which for a receiver that has never been configured is
    // the default of off.
    pushNoiseBlanker(*r);
    pushPanAveraging(*r);
    pushSquelch(*r);
    pushApf(*r);
    pushAnf(*r);
    pushAgcOffLevel(*r);

    // AND ONLY NOW does the sample path learn about it. Last, after the chain is
    // configured, tuned and shifted — so the first block it is ever handed lands
    // in a receiver that is fully set up, rather than one still being assembled.
    publishIoDsps();

    qCInfo(lcHl2) << "HL2: added receiver — DDC" << ddc << "pan" << ids->panId
                  << "WDSP channel" << channelId
                  << "; running" << m_rx.size() << "of" << receiverCeiling();


    // A rate crossing may have committed while this build ran.
    if (m_rateLedger.committed() != builtRateHz) {
        qCInfo(lcHl2) << "HL2: receiver" << ddc << "opened at" << builtRateHz
                      << "Hz but the radio committed to" << m_rateLedger.committed()
                      << "Hz while it built — rebuilding";
        startReceiverDspBuild(uiNumber);
    }
}

bool Hl2Backend::removePanadapter(const QString& panId)
{
    const int ddc = ddcForPan(panId);
    const auto* ids = m_ids.byDdc(ddc);
    if (ddc < 0 || !ids) {
        qCWarning(lcHl2) << "HL2: no receiver behind pan" << panId;
        return false;
    }
    if (m_ids.size() <= 1) {
        // A radio with no receivers is not a state worth being able to reach:
        // there would be nothing to hear, nothing to display, and no pane left
        // to reopen one from. Closing the last pan is refused, not obeyed.
        qCWarning(lcHl2) << "HL2: refusing to close the last receiver";
        return false;
    }
    m_replayUnreopened.clear();   // see createPanadapter()
    // m_txDdc and the active DDC are indices, and removal renumbers every
    // index after the closed one. A role on the closing receiver must move; a
    // role after it must shift down, or it names the wrong receiver.
    const bool txMoved = (ddc == m_txDdc);
    if (txMoved) {
        // Move transmit to DDC 0 in post-removal numbering (always exists,
        // since closing the last receiver is refused), or txSlice() goes null.
        qCInfo(lcHl2) << "HL2: transmit moves from DDC" << ddc
                      << "to 0 — its receiver is closing";
        m_txDdc = 0;
    } else {
        m_txDdc = hl2RoleAfterRemove(m_txDdc, ddc);
    }

    if (ddc == m_activeDdc) {
        // Same for the active slice, and for the same reason: the client's
        // shared controls act on it, so it cannot point at a closed receiver.
        m_activeDdc = 0;
    } else {
        m_activeDdc = hl2RoleAfterRemove(m_activeDdc, ddc);
    }

    const QString removedPanId = ids->panId;
    const int removedUi = ids->uiNumber;

    // Withdraw this receiver's S-meter before its DSP goes; UI numbers are not
    // renumbered, so surviving meters keep their identity. Except receiver 0:
    // its meter is defineMeters()' def(1), declared once per session, and
    // withdrawSliceLevelMeter(0) is a no-op so a reopened UI 0 still has one.
    // Making def(1) per-receiver would also move the TX waveform meters,
    // which derive their slice context from it.
    withdrawSliceLevelMeter(removedUi);

    // Withdraw every chain (empty list) before the wire's receiver count
    // changes, then destroy. publishIoDsps() blocks until the I/O thread has
    // the list, so the fan-out has stopped feeding the doomed chain. A
    // shortened list is unsafe here: erase() shifts survivors while the wire
    // still sends the old slot count, misfeeding every receiver above.
    Hl2RxDsp* doomed = m_rx[static_cast<std::size_t>(ddc)].dsp;
    m_rx[static_cast<std::size_t>(ddc)].dsp = nullptr;
    withdrawIoDsps();
    if (doomed) {
        // deleteLater() posts the destruction to the I/O thread's event loop,
        // which is the only thread allowed to close the WDSP channel this owns.
        doomed->disconnect(this);
        doomed->deleteLater();
    }
    m_rx.erase(m_rx.begin() + ddc);
    m_ids.remove(ddc);        // renumbers DDC indices; UI numbers are untouched
    m_mixPending.clear();     // the per-receiver queues describe the old set
    for (auto& q : m_mixPendingSub)   // build 513
        q.clear();
    m_mixAccum.clear();

    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, "setReceiverCount", Qt::BlockingQueuedConnection,
            Q_ARG(int, static_cast<int>(m_rx.size())));
        // Every SURVIVING receiver may have moved down a hardware slot, and the
        // NCO registers are addressed by that slot. Re-assert all of them, or
        // the receivers after the closed one keep tuning the register that used
        // to be theirs — silently, because nothing reads a NCO back.
        for (const auto& s : m_ids.all()) {
            if (const Receiver* sr = rx(s.ddcIndex)) {
                QMetaObject::invokeMethod(m_metis, "setRxFrequencyHz", Qt::QueuedConnection,
                    Q_ARG(int, s.ddcIndex),
                    Q_ARG(std::uint32_t, ncoCommandHz(sr->ncoHz)));
            }
        }
    }

    // Feed the survivors again. Unconditional and AFTER the block above: only
    // now does a shortened list describe what the wire is sending. Outside the
    // if(m_metis), because a withdrawal that is never undone is permanent
    // silence, and "no wire" must not be the one path that never recovers.
    publishIoDsps();

    qCInfo(lcHl2) << "HL2: closed receiver — pan" << removedPanId << "(UI" << removedUi
                  << "); running" << m_rx.size() << "receiver(s)";

    // BOTH, and in this order. On this backend a slice IS a receiver, so
    // closing one retires the pan and the slice together. Emitting only
    // panRemoved left the SliceModel behind naming a dead pan id, and the next
    // create then failed the capacity guard against a slice count that never
    // fell — "Slice capacity is full" with one receiver running.
    if (SplitVfo* sp = splitOfOwner(removedUi)) {   // build 470: its SPLIT VFO with it
        *sp = {};
        emit sliceRemoved(splitUiOf(removedUi));
        withdrawSliceLevelMeter(splitUiOf(removedUi));   // build 472
    }
    emit sliceRemoved(removedUi);
    emit panRemoved(removedPanId);
    // Closing one can take the set back onto a single band.
    applyBandFilter("close receiver");
    publishWideState();
    // Transmit moved: re-run the new owner's tune, as setTxSlice() does, so the
    // TX register (with the new owner's XIT) leaves the closed receiver.
    if (txMoved) {
        retuneReceiver(m_txDdc);
    }
    // The TX slice may have moved; republish so the indicator follows.
    emitAllSliceState();
    notifyOperatingStateChanged();
    return true;
}

void Hl2Backend::publishWideState()
{
    // Build 280: decided by ADC only -- which ADC each receiver listens to
    // and on which band; the receiver's number plays no part.
    // WIDE: the receive filter bank of this receiver's ADC is BYPASSED,
    // because the receivers on that ADC want different filters -- so that
    // every one of them hears its band (P2Transport::bankFor, the rule the
    // relays follow; build 279). Shown on each pan behind that bank.
    //
    // Build 277 made this per ADC and by the profile of the radio as driven
    // (the HL2 rule before it ignored the ADCs, so a forcedly assigned
    // 7000DLE with receivers on two ADCs showed WIDE). Banks by scheme:
    //  - band-pass (Orion2BandPass): ADC1, and ADC2 when the board has one;
    //  - classic Alex (100/100D/200D): ADC1 only -- ADC2 has no filters, so
    //    a receiver there is never WIDE;
    //  - SaturnBandPass: one selection for both ADCs.
    const anan::BoardProfile profile = ananProfile();
    const int numAdcs = std::clamp(profile.numAdcs, 1, 2);
    const bool legacy = profile.alexScheme == anan::AlexScheme::LegacyHighPassLowPass;
    const auto adcOf = [&](int ddc) {
        return (numAdcs >= 2 && ddc >= 0 && ddc < 2) ? m_ananAdc[ddc] : 0;
    };
    const auto filterKey = [&](double hz) -> int {
        if (legacy)
            return static_cast<int>(anan::legacyAlexHpfFor(hz)) * 256
                + static_cast<int>(anan::p1AlexLpfBitsFor(hz));
        return static_cast<int>(anan::alexRxFilterFor(hz));
    };
    // The bank serving this receiver, or -1 when its ADC has none.
    const auto bankOf = [&](int ddc) -> int {
        const int adc = adcOf(ddc);
        switch (profile.alexScheme) {
        case anan::AlexScheme::Orion2BandPass:
            return (adc == 0 || profile.hasAdc1FilterBank) ? adc : -1;
        case anan::AlexScheme::LegacyHighPassLowPass:
            return adc == 0 ? 0 : -1;
        default:
            return 0;
        }
    };
    int bankKey[2] = {-1, -1};
    bool bankSpanned[2] = {false, false};
    for (int i = 0; i < static_cast<int>(m_rx.size()); ++i) {
        const int bank = bankOf(i);
        if (bank < 0)
            continue;
        // The slice frequency -- what pushAnanTunedFrequencies() sends and the
        // transport's banks follow (P2Transport::bankFor, build 280), so the
        // indicator and the relays agree.
        const int key = filterKey(m_rx[static_cast<std::size_t>(i)].sliceFreqHz);
        if (bankKey[bank] < 0)
            bankKey[bank] = key;
        else if (key != bankKey[bank])
            bankSpanned[bank] = true;
    }
    // Build 388: a bank the FTX receiver sits behind is that receiver's --
    // never bypassed (P2Transport::bankFor, m_filterOwnerRx).
    if (m_ftxDdc >= 0 && m_ftxDdc < static_cast<int>(m_rx.size())) {
        const int ownerBank = bankOf(m_ftxDdc);
        if (ownerBank >= 0)
            bankSpanned[ownerBank] = false;
    }
    for (const auto& ids : m_ids.all()) {
        const int ddc = ids.ddcIndex;
        const int bank = (ddc >= 0 && ddc < static_cast<int>(m_rx.size())) ? bankOf(ddc) : -1;
        emit panWideChanged(ids.panId, bank >= 0 && bankSpanned[bank]);
    }
}

// Thread-affinity check for the RX audio mute helpers below: m_rxAudioMuted
// is read unsynchronised by mixReceiverAudio() on the backend's thread. A
// warning in every build (Q_ASSERT vanishes under QT_NO_DEBUG, i.e.
// RelWithDebInfo), plus Q_ASSERT_X to stop debug runs at the call.
static void hl2RequireBackendThread(const QObject* owner, const char* what)
{
    if (owner->thread() == QThread::currentThread()) {
        return;
    }
    qCWarning(lcHl2) << "HL2:" << what
                     << "was called from a thread that does not own the "
                        "backend. m_rxAudioMuted is read without "
                        "synchronisation by mixReceiverAudio(), so this is a "
                        "torn receive-audio gate, not a style point.";
    Q_ASSERT_X(false, what, "called off the Hl2Backend's own thread");
}

void Hl2Backend::applyRxAudioMute(bool muted)
{
    hl2RequireBackendThread(this, "applyRxAudioMute");
    if (muted != m_rxAudioMuted)
        ananUnkeyEvent(muted ? QStringLiteral("RX audio mute") : QStringLiteral("RX audio unmute"));
    m_rxAudioMuted = muted;
    if (m_audioMixer)   // build 373: the same hold, on the audio thread, from its next block
        m_audioMixer->setMuted(muted);
    // ANAN fork build 881: the end of the receive-audio hold also ends the
    // per-receiver mutes of the over (Auto Mute ... on TX); a global mute
    // replaces them.
    {
        bool cleared = false;
        for (Receiver& r : m_rx) {
            if (r.txMuted) {
                r.txMuted = false;
                cleared = true;
            }
        }
        if (cleared)
            pushAudioMix();
    }
    // Build 594: the radio speaker's path through the over (ananIoCodecAudio).
    m_codecRxHeld.store(muted, std::memory_order_relaxed);
    if (!muted)
        m_codecRxReleaseMs.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch()).count(),
                                 std::memory_order_relaxed);
    // Record the moment sampling is asked to RESUME at the site that actually
    // asks for it, which since #5497 is HERE and not at the top of
    // applyKeying(): on the unkey edge the request is now made a hold later
    // than the key edge, and a stamp taken at the key edge would have told
    // SliceSamplingGate the chain was sampling for the whole of the hold. The
    // queued delivery to the DSP thread still leaves one block of skew, which
    // is the skew the gate was built to answer — it reads the stamp Hl2RxDsp
    // writes while unmuted rather than trusting this request.
    m_sliceSampling.setRequested(!muted, hl2::steadyNowNs());
    for (Receiver& r : m_rx) {
        if (r.dsp) {
            QMetaObject::invokeMethod(r.dsp, "setAudioMuted", Qt::QueuedConnection,
                Q_ARG(bool, muted));
        }
    }    ananPushCodecMix();
}

void Hl2Backend::publishTransmitState()
{
    const bool transmitting = m_keyed || m_radioPtt;
    if (transmitting == m_publishedTransmit) {
        return;
    }
    m_publishedTransmit = transmitting;
    TransmitDelta delta;
    delta.mox = transmitting;
    emit transmitChanged(delta);
}

void Hl2Backend::onRadioPttChanged(bool keyed)
{
    hl2RequireBackendThread(this, "onRadioPttChanged");
    ananUnkeyEvent(keyed ? QStringLiteral("radio PTT on") : QStringLiteral("radio PTT off"));
    if (keyed && m_txEngine)
        m_txEngine->armCapture();   // TX capture from the press (transmit thread)
    m_radioPttDown = keyed;
    if (keyed) {
        // ANAN-100D port (31.10, click test): the receivers are already
        // blanked on the radio speaker (the I/O-thread hook). Key the host
        // 60 ms later, so the T/R switching our MOX causes happens inside that
        // blank -- the order MOX itself has (mute first, then key).
        // ANAN-100D port (31.10, latency): no longer 60 ms later -- the
        // receivers are silenced at the status edge on the I/O thread now
        // (pressBlank), so the host keys at once.
        emit ananHardwarePtt(true);
        return;
    }
    // ANAN-100D port: the ANAN does not transmit on its own PTT; ask the
    // host to key (and to unkey on release). Nothing is published here: the
    // host's own keying does that.
    emit ananHardwarePtt(keyed);
}

// ANAN fork build 881 (operator, 28.11): Thetis Setup > RX2 "Auto Mute RX2
// on TX" (RX2 muted while transmitting; off: heard, e.g. to monitor the own
// signal) and "Auto Mute RX1 on VFO B TX" (RX1 muted while VFO B transmits),
// both on by default; the transmitting VFO's receiver is always muted. With
// receivers A ... D: A is Thetis' RX1, B ... D are its RX2 (build 882). The
// sub receivers A' / B' go with their receiver (subInMix: out of the mix and
// of the radio speaker when it is muted; their DSP clone takes its AGC
// hold), as Thetis' RX1 sub receiver with RX1. A receiver PureSignal holds on
// transmit (P2Transport::heldReceiverMask) gets silence either way.
bool Hl2Backend::ananRxAudibleOnTx(int ddc) const
{
    if (ddc < 0 || ddc >= static_cast<int>(m_rx.size()) || ddc == m_txDdc)
        return false;
    const Hl2ReceiverIds* ids = m_ids.byDdc(ddc);
    if (!ids)
        return false;
    // ANAN fork build 1170 (operator, 26.12: "that is DUP for one receiver --
    // it just goes on working"; "yes, do it"): with the transmitter shared, an
    // FTX over (the FTX receiver transmitting, borrowed) leaves every other
    // receiver working as in DUP, whatever its Auto Mute -- it is muted only
    // on its own transmissions.
    {
        const auto& fs = ftx::FtxState::instance();
        if (fs.shareTx && fs.onAir && m_ftxDdc >= 0 && m_txDdc == m_ftxDdc && ddc != m_ftxDdc)
            return true;
    }
    auto& st = AppSettings::instance();
    const QString key = ids->uiNumber == 0 ? QStringLiteral("AnanAutoMuteRxAOnOtherTx")
                                           : QStringLiteral("AnanAutoMuteOtherRxOnTx");
    return st.value(key, QStringLiteral("True")).toString() != QLatin1String("True");
}

bool Hl2Backend::ananAnyRxAudibleOnTx() const
{
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        const Receiver& r = m_rx[i];
        if (r.dsp && !r.audioMuted && static_cast<int>(i) != m_ftxDdc
            && ananRxAudibleOnTx(static_cast<int>(i)))
            return true;
    }
    return false;
}

bool Hl2Backend::ananAnyTxMuted() const
{
    for (const Receiver& r : m_rx)
        if (r.txMuted)
            return true;
    return false;
}

void Hl2Backend::releaseRxAudioMuteAfterHold()
{
    hl2RequireBackendThread(this, "releaseRxAudioMuteAfterHold");
    if (!m_rxAudioMuted && !ananAnyTxMuted()) {   // build 881: nor a receiver muted for the over
        // Nothing is being held, so there is nothing to defer. This is the
        // ordinary path when the TX audio monitor is on: the key edge never
        // muted anything, and starting a 70 ms timer to un-mute an unmuted
        // chain would be a lie in the trace and a spurious wake-up.
        if (m_unkeyUnmuteTimer) {
            m_unkeyUnmuteTimer->stop();
        }
        return;
    }
    if (m_unkeyUnmuteHoldMs <= 0 || !m_unkeyUnmuteTimer) {
        applyRxAudioMute(false);
        return;
    }
    // start() on a running single-shot timer RESTARTS it, which is the
    // behaviour a second unkey inside the window wants: that unkey has its own
    // T/R turnaround to cover and inherits none of the elapsed time of the
    // first. The bench build this fix comes from did not coalesce them.
    m_unkeyUnmuteTimer->start(m_unkeyUnmuteHoldMs + m_unkeyRfTailMs);   // build 632: + the RF tail
}

void Hl2Backend::ananApplyCodecSettings()
{
    auto& st = AppSettings::instance();
    // The ANAN-100D always has its codec (headphone / speaker out, mic in).
    m_hw.codec = Hl2HardwareOptions::Codec::Ak4951;
    // The title bar's Codec volume (independent of the PC volume): level and
    // mute, both persisted there.
    const bool codecMuted = st.value(QStringLiteral("CodecMuted"), QStringLiteral("False")).toString()
                            == QLatin1String("True");
    m_hw.speakerLevelPercent = codecMuted
        ? 0 : std::clamp(st.value(QStringLiteral("CodecVolume"), 1).toInt(), 0, 100);
    // Build 498: "Codec Level Compensation" (radio settings), a global trim
    // of everything sent to the codec.
    m_codecCompDb = std::clamp(st.value(QStringLiteral("AnanCodecLevelCompDb"), 0).toInt(),
                               kCodecCompMinDb, kCodecCompMaxDb);
    // 06.11: PC (0) and CDC (1) both go through the TX voice chain
    // (AudioEngine). The TEST source is gone from the list (the PureSignal
    // widget has its own 2-tone); an old stored 2 reads as PC.
    const int micSource = st.value(QStringLiteral("AnanMicSource"), 0).toInt() == 1 ? 1 : 0;
    const bool testTone = false;
    const bool fromRadio = testTone;
    const bool cdc = micSource == 1;
    if (fromRadio != m_ananMicFromRadio || testTone != m_ananTestTone || cdc != m_ananCodecToChain.load()) {
        m_ananMicFromRadio = fromRadio;
        m_micFromRadioIo.store(fromRadio, std::memory_order_relaxed);
        m_ananTestTone = testTone;
        m_ananCodecToChain.store(cdc);
        if (m_txEngine) {
            m_txEngine->setMicFromRadio(fromRadio);
            m_txEngine->setTestTone(testTone);
        }

        qCInfo(lcHl2) << "ANAN: microphone"
                      << (testTone ? "TEST two-tone (700 + 1900 Hz)"
                                   : cdc ? "CDC (radio codec), through the TX voice chain"
                                         : "PC (computer), through the TX voice chain");
        emit ananCodecMicInputChanged(cdc);
        pushTxCompressor();
    }
    const int boost = st.value(QStringLiteral("AnanMicBoost"), QStringLiteral("True")).toString()
                              == QLatin1String("True") ? 1 : 0;
    if (boost != m_ananMicBoostPushed && m_metis) {
        m_ananMicBoostPushed = boost;
        QMetaObject::invokeMethod(m_metis, "setMicBoost", Qt::QueuedConnection, Q_ARG(bool, boost == 1));
    }
}

// ---- ANAN-100D port: TX capture (diagnostics) ----------------------------
// Every transmission with the radio microphone leaves
// <logs>/txcap-mic.wav (the latest only): 24 kHz float stereo, left = the raw
// radio microphone, right = what this backend hands the modulator (after the
// high-pass, the fade-in, mic gain and PROC; zero while not keyed). It starts
// 1.5 s before the key (or the radio PTT press, whichever is first) and ends
// at the unkey, at most 20 s.
void Hl2Backend::ananCaptureRaw(const std::vector<float>& raw)
{
    constexpr std::size_t kPre = 36000;     // 1.5 s
    constexpr std::size_t kMax = 480000;    // 20 s
    if (!m_capActive && (m_keyed || m_capArmed)) {
        m_capActive = true;
        m_capRaw.assign(m_capPre.begin(), m_capPre.end());
        m_capMod.assign(m_capRaw.size(), 0.0f);
        m_capPttAt = m_capArmed ? static_cast<long long>(m_capRaw.size()) : -1;
        m_capKeyAt = -1;
    }
    if (m_capActive) {
        if (m_keyed && m_capKeyAt < 0)
            m_capKeyAt = static_cast<long long>(m_capRaw.size());
        if (m_capRaw.size() < kMax)
            m_capRaw.insert(m_capRaw.end(), raw.begin(), raw.end());
        const long long len = static_cast<long long>(m_capRaw.size());
        if (!m_keyed && m_capKeyAt >= 0)
            ananCaptureWrite();                       // the unkey
        else if (!m_keyed && m_capKeyAt < 0 && len - std::max(0LL, m_capPttAt) > 12000)
            ananCaptureWrite();                       // radio PTT, no key within 0.5 s
        else if (static_cast<std::size_t>(len) >= kMax)
            ananCaptureWrite();
    } else {
        m_capPre.insert(m_capPre.end(), raw.begin(), raw.end());
        while (m_capPre.size() > kPre)
            m_capPre.pop_front();
    }
    m_capArmed = false;
}

void Hl2Backend::ananCaptureMod(const std::vector<float>* mod, std::size_t n)
{
    if (!m_capActive)
        return;
    if (m_capMod.size() + n > m_capRaw.size())
        n = m_capRaw.size() > m_capMod.size() ? m_capRaw.size() - m_capMod.size() : 0;
    if (mod)
        m_capMod.insert(m_capMod.end(), mod->begin(), mod->begin() + static_cast<std::ptrdiff_t>(n));
    else
        m_capMod.insert(m_capMod.end(), n, 0.0f);
}

void Hl2Backend::ananCaptureMark(bool radioPtt)
{
    if (radioPtt) {
        if (m_capActive) {
            if (m_capPttAt < 0)
                m_capPttAt = static_cast<long long>(m_capRaw.size());
        } else {
            m_capArmed = true;
        }
    }
}

void Hl2Backend::ananCaptureWrite()
{
    m_capActive = false;
    m_capPre.clear();
    const std::size_t n = std::min(m_capRaw.size(), m_capMod.size());
    if (n < 2400) {
        m_capRaw.clear();
        m_capMod.clear();
        return;
    }
    const QString dir = QFileInfo(LogManager::instance().logFilePath()).absolutePath();
    // A long transmission (an "aaaa" test) is not overwritten by the short
    // presses that follow it.
    const QString path = dir + (n >= 3 * 24000 ? QStringLiteral("/txcap-mic.wav")
                                               : QStringLiteral("/txcap-mic-short.wav"));
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        auto u32 = [&f](quint32 v) { f.write(reinterpret_cast<const char*>(&v), 4); };
        auto u16 = [&f](quint16 v) { f.write(reinterpret_cast<const char*>(&v), 2); };
        const quint32 dataBytes = static_cast<quint32>(n * 2 * sizeof(float));
        f.write("RIFF", 4); u32(36 + dataBytes); f.write("WAVE", 4);
        f.write("fmt ", 4); u32(16); u16(3); u16(2); u32(24000); u32(24000 * 8); u16(8); u16(32);
        f.write("data", 4); u32(dataBytes);
        std::vector<float> inter(2 * n);
        for (std::size_t i = 0; i < n; ++i) {
            inter[2 * i] = m_capRaw[i];
            inter[2 * i + 1] = m_capMod[i];
        }
        f.write(reinterpret_cast<const char*>(inter.data()), static_cast<qint64>(dataBytes));
        f.close();
        qCInfo(lcHl2).nospace()
            << "ANAN TX capture: " << path << " (" << QString::number(n / 24000.0, 'f', 2)
            << " s; radio PTT at " << (m_capPttAt >= 0 ? QString::number(m_capPttAt / 24.0, 'f', 1) : QStringLiteral("-"))
            << " ms, host key at " << (m_capKeyAt >= 0 ? QString::number(m_capKeyAt / 24.0, 'f', 1) : QStringLiteral("-"))
            << " ms)";
    }
    m_capRaw.clear();
    m_capMod.clear();
}

// I/O thread. <logs>/txcap-spk.wav (latest only): 24 kHz float stereo of the
// radio-speaker feed around the radio's PTT press -- left = the receivers'
// mix, right = MON, both times the codec gain (1.0 = full scale), 1.5 s
// before the press to 2 s after; the press is logged as a sample offset.
void Hl2Backend::spkCapture(float gain)
{
    constexpr std::size_t kPre = 2 * 36000;    // 1.5 s, stereo
    constexpr std::size_t kPost = 2 * 48000;   // 2 s, stereo
    const std::size_t frames = m_ioMonOut.size();
    if (m_spkCapArmed && !m_spkCapActive) {
        m_spkCapActive = true;
        m_spkCap.assign(m_spkCapPre.begin(), m_spkCapPre.end());
        m_spkCapPressAt = m_spkCap.size() / 2;
    }
    m_spkCapArmed = false;
    auto& dst = m_spkCapActive ? m_spkCapBuf : m_spkCapPreBuf;
    dst.clear();
    for (std::size_t f = 0; f < frames; ++f) {
        dst.push_back(gain * 0.5f * (m_ioMixOut[2 * f] + m_ioMixOut[2 * f + 1]));
        dst.push_back(gain * m_ioMonOut[f]);
    }
    if (!m_spkCapActive) {
        m_spkCapPre.insert(m_spkCapPre.end(), dst.begin(), dst.end());
        while (m_spkCapPre.size() > kPre)
            m_spkCapPre.pop_front();
        return;
    }
    m_spkCap.insert(m_spkCap.end(), dst.begin(), dst.end());
    if (m_spkCap.size() < 2 * m_spkCapPressAt + kPost)
        return;
    m_spkCapActive = false;
    m_spkCapPre.clear();
    float pk = 0.0f;
    std::size_t pkAt = 0;
    for (std::size_t i = 0; i < m_spkCap.size(); i += 2)
        if (std::abs(m_spkCap[i]) > pk) { pk = std::abs(m_spkCap[i]); pkAt = i / 2; }
    const QString path = QFileInfo(LogManager::instance().logFilePath()).absolutePath()
                         + QStringLiteral("/txcap-spk.wav");
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        auto u32 = [&f](quint32 v) { f.write(reinterpret_cast<const char*>(&v), 4); };
        auto u16 = [&f](quint16 v) { f.write(reinterpret_cast<const char*>(&v), 2); };
        const quint32 bytes = static_cast<quint32>(m_spkCap.size() * sizeof(float));
        f.write("RIFF", 4); u32(36 + bytes); f.write("WAVE", 4);
        f.write("fmt ", 4); u32(16); u16(3); u16(2); u32(24000); u32(24000 * 8); u16(8); u16(32);
        f.write("data", 4); u32(bytes);
        f.write(reinterpret_cast<const char*>(m_spkCap.data()), static_cast<qint64>(bytes));
    }
    qCInfo(lcHl2).nospace()
        << "ANAN speaker capture: " << path << ", radio PTT at "
        << QString::number(m_spkCapPressAt / 24.0, 'f', 1) << " ms; receivers' loudest "
        << QString::number(20.0 * std::log10(std::max(pk, 1e-9f)), 'f', 1) << " dBFS at "
        << QString::number(pkAt / 24.0, 'f', 1) << " ms (before the 250 ms blank)";
    m_spkCap.clear();
}

void Hl2Backend::ananUnkeyEvent(const QString& what)
{
    if (!m_ukPost)
        return;
    m_ukEvents << QStringLiteral("+%1 %2").arg(m_ukClock.elapsed()).arg(what);
}

void Hl2Backend::ananUnkeyTraceSample()
{
    const Receiver* r0 = rx(0);
    if (r0 && r0->dsp) {
        m_ukCur.agc = r0->dsp->ananAgcGainDb();
        m_ukCur.inPk = r0->dsp->ananTakeInPeak();
        m_ukCur.outPk = r0->dsp->ananTakeOutPeak();
    }
    m_ukRows.push_back(m_ukCur);
    m_ukCur = {};
    if (m_ukKeyed) {
        while (m_ukRows.size() > 12)   // the last 300 ms of the over
            m_ukRows.pop_front();
        return;
    }
    if (m_ukPost && m_ukClock.elapsed() >= 6000)
        ananUnkeyTraceDump();
}

void Hl2Backend::ananUnkeyTraceDump()
{
    m_ukPost = false;
    if (m_ukTimer)
        m_ukTimer->stop();
    auto line = [this](auto get) {
        QString out;
        for (int i = 0; i < static_cast<int>(m_ukRows.size()); ++i) {
            if (i == m_ukUnkeyRow)
                out += QStringLiteral("| ");
            out += get(m_ukRows[static_cast<std::size_t>(i)]) + QLatin1Char(' ');
        }
        return out;
    };
    auto num = [](float v) {
        return v <= -998.0f ? QStringLiteral("_") : QString::number(v, 'f', 0);
    };
    auto db = [](float v) {
        return v <= 0.0f ? QStringLiteral("_")
                         : QString::number(20.0 * std::log10(std::max(v, 1e-9f)), 'f', 0);
    };
    qCInfo(lcHl2).noquote() << "ANAN unkey test, RX1, 25 ms rows from -300 ms (| = unkey):";
    qCInfo(lcHl2).noquote() << "  S-meter dBm:     " << line([&](const AnanUkRow& r) { return num(r.sMeter); });
    qCInfo(lcHl2).noquote() << "  pan max dBm:     " << line([&](const AnanUkRow& r) { return num(r.panMax); });
    qCInfo(lcHl2).noquote() << "  pan floor dBm:   " << line([&](const AnanUkRow& r) { return num(r.panFloor); });
    qCInfo(lcHl2).noquote() << "  AGC gain dB:     " << line([&](const AnanUkRow& r) { return num(r.agc); });
    qCInfo(lcHl2).noquote() << "  DSP in pk dBFS:  " << line([&](const AnanUkRow& r) { return db(r.inPk); });
    qCInfo(lcHl2).noquote() << "  DSP out pk dBFS: " << line([&](const AnanUkRow& r) { return db(r.outPk); });
    qCInfo(lcHl2).noquote() << "  events (ms):     " << m_ukEvents.join(QStringLiteral("; "));
    m_ukRows.clear();
    m_ukEvents.clear();
}

void Hl2Backend::ananUnkeyIqFeed(const std::vector<std::complex<float>>& iq)
{
    const int rate = std::max(48000, m_ukIqRate.load(std::memory_order_relaxed));
    const std::size_t pre = static_cast<std::size_t>(rate / 2);
    if (m_ukIqRing.size() != pre) {
        m_ukIqRing.assign(pre, {});
        m_ukIqPos = 0;
    }
    if (!m_ukIqActive && m_ukIqArm.exchange(false, std::memory_order_acq_rel)) {
        m_ukIqActive = true;
        m_ukIq.clear();
        m_ukIq.reserve(pre + static_cast<std::size_t>(rate) * 3);
        for (std::size_t i = 0; i < pre; ++i)
            m_ukIq.push_back(m_ukIqRing[(m_ukIqPos + i) % pre]);
        m_ukIqMark = m_ukIq.size();
    }
    if (!m_ukIqActive) {
        for (const auto& v : iq) {
            m_ukIqRing[m_ukIqPos] = v;
            m_ukIqPos = (m_ukIqPos + 1) % pre;
        }
        return;
    }
    m_ukIq.insert(m_ukIq.end(), iq.begin(), iq.end());
    if (m_ukIq.size() < m_ukIqMark + static_cast<std::size_t>(rate) * 3)
        return;
    m_ukIqActive = false;
    // Peak per 20 ms, -100 .. +2000 ms around the unkey.
    const std::size_t bin = static_cast<std::size_t>(rate / 50);
    QString pk;
    for (long b = -5; b < 100; ++b) {
        const long start = static_cast<long>(m_ukIqMark) + b * static_cast<long>(bin);
        if (start < 0)
            continue;
        float m = 0.0f;
        for (std::size_t i = 0; i < bin && static_cast<std::size_t>(start) + i < m_ukIq.size(); ++i)
            m = std::max(m, std::abs(m_ukIq[static_cast<std::size_t>(start) + i]));
        if (b == 0)
            pk += QStringLiteral("| ");
        pk += QString::number(20.0 * std::log10(std::max(m, 1e-9f)), 'f', 0) + QLatin1Char(' ');
    }
    const QString path = QFileInfo(LogManager::instance().logFilePath()).absolutePath()
                         + QStringLiteral("/rxcap-unkey-iq.wav");
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        auto u32 = [&f](quint32 v) { f.write(reinterpret_cast<const char*>(&v), 4); };
        auto u16 = [&f](quint16 v) { f.write(reinterpret_cast<const char*>(&v), 2); };
        const quint32 bytes = static_cast<quint32>(m_ukIq.size() * 2 * sizeof(float));
        f.write("RIFF", 4); u32(36 + bytes); f.write("WAVE", 4);
        f.write("fmt ", 4); u32(16); u16(3); u16(2); u32(static_cast<quint32>(rate));
        u32(static_cast<quint32>(rate) * 8); u16(8); u16(32);
        f.write("data", 4); u32(bytes);
        f.write(reinterpret_cast<const char*>(m_ukIq.data()), static_cast<qint64>(bytes));
    }
    qCInfo(lcHl2).noquote() << "ANAN unkey IQ: " << path << " (" << rate
                            << " Hz, I/Q, unkey at 500 ms); RX1 IQ peak dBFS per 20 ms from -100 ms: " << pk;
    m_ukIq.clear();
    m_ukIq.shrink_to_fit();
}

// Build 439 (operator, 15.11): Dither / Random per ADC, set in the receivers'
// ANT menus (keys AnanAdc1Dither / AnanAdc1Random / AnanAdc2Dither /
// AnanAdc2Random, global, off by default); pushed when they change.
void Hl2Backend::ananPushAdcDitherRandom()
{
    if (!m_metis)
        return;
    auto& st = AppSettings::instance();
    auto on = [&st](const char* k) {
        return st.value(QString::fromLatin1(k), QStringLiteral("False")).toString() == QLatin1String("True");
    };
    const int dither = (on("AnanAdc1Dither") ? 1 : 0) | (on("AnanAdc2Dither") ? 2 : 0);
    const int random = (on("AnanAdc1Random") ? 1 : 0) | (on("AnanAdc2Random") ? 2 : 0);
    const int sig = dither | (random << 4);
    if (sig == m_ananDitherRandomSig)
        return;
    m_ananDitherRandomSig = sig;
    QMetaObject::invokeMethod(m_metis, "setAdcDitherRandom", Qt::QueuedConnection,
                              Q_ARG(int, dither), Q_ARG(int, random));
}

void Hl2Backend::ananPushCwKeyer()
{
    if (!m_metis)
        return;
    auto& st = AppSettings::instance();
    auto flag = [&st](const char* key) {
        return st.value(QLatin1String(key), QStringLiteral("False")).toString()
               == QLatin1String("True");
    };
    // The keyer is on only while the TX receiver is in CW: in any other mode
    // the paddles must not key the radio.
    const Receiver* txRx = rx(m_txDdc);
    const QString mode = txRx ? txRx->mode.toUpper() : QString();
    anan::CwKeyerOptions k;
    k.enabled = mode == QLatin1String("CW") || mode == QLatin1String("CWU")
                || mode == QLatin1String("CWL");
    // ANAN fork build 668 (operator, 24.11: "a user says that in CW, TUNE
    // sends some Morse elements; as I remember nothing of the kind should
    // go"). OUR ERROR: TUNE in CW kept the radio's FPGA keyer on (with
    // break-in) under the TUNE carrier, so the radio's own keying went on
    // the air with it. Thetis (console.cs chkTUN_CheckedChanged): in CWL /
    // CWU it switches the firmware keyer off (CWFWKeyer = false) for the
    // TUNE and back on after it. The same here: no FPGA keyer while TUNE is
    // up -- the TUNE tone (at the DUC frequency, the CW carrier's own) goes
    // out as in any other mode; the keyer is back with the carrier's end
    // (setTune, and the periodic push for every other unkey).
    if (m_tuning)
        k.enabled = false;
    // In CW the radio's FPGA keyer makes the carrier itself, on the DUC
    // frequency (the slice's carrier, the RX filter's centre). Whatever the
    // host sends as TX IQ goes out between and around the elements: the
    // radio-mic PTT gave voice in CW, and the modulator's 300..900 Hz CW
    // passband put a hump ~600 Hz off the filter centre. So in CW the host
    // sends silence.
    // ANAN fork build 906: a Red Pitaya takes no key lines from the PC
    // (MetisClient::radioIgnoresCwLines): CW from the program -- the text
    // keyer (CWX / TCI macros), the PC key -- is the host's carrier under MOX
    // there, as on the Hermes-Lite 2, so the host is not silenced in CW.
    // Its own keyer (paddles on its pins) stays on.
    const bool hostCw = m_metis && m_metis->radioIgnoresCwLines();
    m_ananCwTxSilent.store(k.enabled && !hostCw, std::memory_order_relaxed);
    // Build 924 silenced the modulator in CW on the Red Pitaya too; build 927
    // (operator: "the muting must be only while a macro is sent") takes that
    // back -- the macro's own gate is P2Transport::setMacroVoiceGate (see
    // sendCwText).
    if (m_txEngine)
        m_txEngine->setCwSilent(k.enabled && !hostCw);
    // ANAN fork build 1013 (operator, 07.12, a Red Pitaya user's log: the
    // microphone goes out in CW). Pavel Demin's Red Pitaya server
    // (sdr-transceiver-hpsdr.c) does not block the host's I/Q "in CW": it
    // writes them to the DAC whenever its keyer is idle (tx_mux_data == 0)
    // and the host's MOX or its own PTT pin is set; its keyer takes the DAC
    // only from the first element to the end of the hang (cw_on ..
    // cw_ptt_off; hang 10 ms, shorter than a 35 WPM element space). So the
    // mic PTT in CW gave voice, and under the keyer's PTT (which raises our
    // MOX) the modulator's microphone went out between the elements. Now in
    // CW the microphone itself is blocked on every radio: the modulator's
    // input is silence (Hl2TxDsp::setMicBlocked). The host's CW carrier
    // (macros, the PC key -- the transport's own branch) and TUNE (the
    // keyer is off under it) are not the modulator and keep going.
    if (m_txDsp) {
        if (m_txDsp->micBlocked() != k.enabled)
            qCInfo(lcHl2) << "ANAN TX: microphone" << (k.enabled ? "blocked (CW)" : "open");
        m_txDsp->setMicBlocked(k.enabled);
    }
    // Build 840: the CW key trim follows the keyer on / off at once.
    if (m_ananLastDrivePercent >= 0 && m_ananPaCalApplied != ananPaCalKey())
        applyDrive(m_ananLastDrivePercent);
    k.mode = std::clamp(st.value(QStringLiteral("AnanKeyerMode"), 2).toInt(), 0, 2);
    k.speedWpm = std::clamp(st.value(QStringLiteral("AnanKeyerSpeed"), 20).toInt(), 10, 63);
    k.weight = std::clamp(st.value(QStringLiteral("AnanKeyerWeight"), 50).toInt(), 33, 66);
    k.paddleSwap = flag("AnanPaddleSwap");
    k.strictSpacing = flag("AnanKeyerAutoSpace");
    // MicronSDR: 0..99 % -> 0..255 on the wire.
    const int pct = std::clamp(st.value(QStringLiteral("AnanSideToneLevelPct"), 50).toInt(), 0, 99);
    k.sidetoneLevel = static_cast<int>(std::lround(255.0 * pct / 99.0));
    k.sidetoneHz = std::clamp(st.value(QStringLiteral("AnanSideToneFreq"), 700).toInt(), 400, 1000);
    // ANAN fork build 1014 (operator, 07.12: "our CW offset looks fixed; it
    // must be taken from the Side tone -> Frequency slider and applied at
    // once in receive"). The receive CW pitch (the BFO offset of every CW
    // receiver, setCwPitch) is the CW applet's side tone frequency: kept to
    // it here, every 300 ms and on each mode change, whatever else set it
    // (a pitch restored with the session, CAT); the slider itself pushes it
    // at once through TransmitModel (MainWindow). Before 1014 the pitch was
    // TransmitModel's own (600 Hz unless set elsewhere) while the radio's
    // side tone, and so the operator's ear, sat at this frequency.
    if (k.sidetoneHz != m_cwPitchHz) {
        qCInfo(lcHl2) << "HL2: receive CW pitch" << m_cwPitchHz << "->" << k.sidetoneHz
                      << "Hz (the CW applet's side tone frequency)";
        setCwPitch(k.sidetoneHz);
    }
    k.hangMs = std::clamp(st.value(QStringLiteral("AnanHangTime"), 250).toInt(), 10, 1000);
    k.demo = flag("AnanCwDemo");
    // ANAN fork build 1224 (operator, 30.12: "break-in in CW does not switch
    // off"): it was always on here. The CW applet's "Break-in" (on by
    // default): on, the radio's keyer keys T/R itself and holds it for the
    // hang time (and its paddle raises our MOX); off, the paddle gives the
    // side tone only and CW goes out only under MOX / PTT.
    k.breakIn = st.value(QStringLiteral("AnanCwBreakIn"), QStringLiteral("True")).toString()
                == QLatin1String("True");
    // ANAN-100D port (operator, 31.10): the transmitter's readiness delay,
    // TX applet "RF Delay", 25 ms by default; the voice start follows it too
    // (P2Transport::fillTxPacket).
    k.rfDelayMs = std::clamp(st.value(QStringLiteral("AnanRfDelayMs"), 25).toInt(), 1, 255);
    m_ananRfDelayMs = k.rfDelayMs;   // build 632: the unkey's RF tail
    const QByteArray sig = QByteArray::number(k.enabled) + ',' + QByteArray::number(k.mode) + ','
        + QByteArray::number(k.speedWpm) + ',' + QByteArray::number(k.weight) + ','
        + QByteArray::number(k.paddleSwap) + ',' + QByteArray::number(k.strictSpacing) + ','
        + QByteArray::number(k.sidetoneLevel) + ',' + QByteArray::number(k.sidetoneHz) + ','
        + QByteArray::number(k.hangMs) + ',' + QByteArray::number(k.demo) + ','
        + QByteArray::number(k.rfDelayMs) + ',' + QByteArray::number(k.breakIn);   // build 1224
    if (sig == m_ananCwKeyerPushed)
        return;
    m_ananCwKeyerPushed = sig;
    auto* t = static_cast<anan::P2Transport*>(m_metis);
    QMetaObject::invokeMethod(t, [t, k] { t->setCwKeyer(k); }, Qt::QueuedConnection);
}

// ANAN fork build 1230 (operator, 31.12): the FM applet. Its options are in
// AppSettings (AnanFmState.h), read here on the 300 ms tick and at once on
// the applet's "anan.fm" call. Each receiver's chain and the modulator drop
// a push that changes nothing, so every tick sends them (a receiver made
// since, a rebuilt chain, gets them too).
void Hl2Backend::ananPushFm()
{
    const anan::FmOptions o = anan::FmOptions::load();
    auto& fs = anan::AnanFmState::instance();
    // Receive: the tone squelch on the receive tone; the notch on the tone in
    // use (the squelch's, else the transmitter's), as upstream on 254.1 Hz
    // without either.
    QVariantMap rxm;
    rxm.insert(QStringLiteral("squelch"), o.rxToneSql);
    rxm.insert(QStringLiteral("squelchHz"), o.rxToneHz);
    rxm.insert(QStringLiteral("scan"), fs.scanWanted.load(std::memory_order_relaxed));
    rxm.insert(QStringLiteral("notch"), o.rxNotch);
    rxm.insert(QStringLiteral("notchHz"), o.rxToneSql ? o.rxToneHz : o.txCtcss ? o.txToneHz : 254.1);
    rxm.insert(QStringLiteral("deviationHz"), o.deviationHz);
    for (Receiver& r : m_rx) {
        if (r.dsp)
            QMetaObject::invokeMethod(r.dsp, "setFmTone", Qt::QueuedConnection, Q_ARG(QVariantMap, rxm));
    }
    // Transmit.
    if (m_txDsp) {
        QVariantMap txm;
        txm.insert(QStringLiteral("ctcss"), o.txCtcss);
        txm.insert(QStringLiteral("ctcssHz"), o.txToneHz);
        txm.insert(QStringLiteral("ctcssPct"), o.txTonePct);
        txm.insert(QStringLiteral("deviationHz"), o.deviationHz);
        txm.insert(QStringLiteral("tone1750"), m_fm1750);
        txm.insert(QStringLiteral("tone1750Pct"), o.tone1750Pct);
        QMetaObject::invokeMethod(m_txDsp, "setFmOptions", Qt::QueuedConnection, Q_ARG(QVariantMap, txm));
    }
    fs.tone1750.store(m_fm1750, std::memory_order_relaxed);
    // The repeater offset: the transmitter's register follows a change at
    // once (setTxFrequency adds it in FM only, so a mode change is caught here
    // too).
    const Receiver* txRx = rx(m_txDdc);
    const bool fmMode = txRx && (txRx->mode.compare(QLatin1String("FM"), Qt::CaseInsensitive) == 0
                                 || txRx->mode.compare(QLatin1String("NFM"), Qt::CaseInsensitive) == 0);
    const double wanted = o.offsetHz();
    if (wanted != m_fmOffsetHz) {
        qCInfo(lcHl2).noquote() << QStringLiteral("ANAN FM: repeater offset %1 kHz (%2)")
                                       .arg(wanted / 1e3, 0, 'f', 1)
                                       .arg(o.rptDir == 0 ? QStringLiteral("simplex")
                                            : o.rptDir > 0 ? QStringLiteral("plus") : QStringLiteral("minus"));
        m_fmOffsetHz = wanted;
    }
    bool onSplit = false;
    for (int so = 0; so < kSplitOwners; ++so) {
        const SplitVfo& sp = m_splits[static_cast<std::size_t>(so)];
        if (sp.on && sp.tx && m_txDdc == ddcForSlice(so))
            onSplit = true;
    }
    const double effective = (fmMode && !onSplit) ? m_fmOffsetHz : 0.0;
    if (m_metis && effective != m_fmOffsetApplied && m_txWantedDialHz > 0.0)
        setTxFrequency(m_txWantedDialHz);
    // Back to the applet.
    fs.connected.store(m_metis != nullptr, std::memory_order_relaxed);
    fs.fmMode.store(fmMode, std::memory_order_relaxed);
    fs.dialHz.store(m_txWantedDialHz, std::memory_order_relaxed);
    fs.txHz.store(m_txWantedHz, std::memory_order_relaxed);
    fs.offsetHz.store(m_fmOffsetApplied, std::memory_order_relaxed);
    {
        QString refusal;
        if (m_txWantedHz > 0.0 && (!txInAmateurBand(m_txWantedHz) || !fmOffsetBandOk(m_txWantedHz)))
            refusal = transmitRefusalText(m_txWantedHz);
        fs.setRefusal(refusal);
    }
    if (txRx && txRx->dsp) {
        const Hl2RxDsp::FmToneReading t = txRx->dsp->fmToneReading();
        fs.toneValid.store(t.valid, std::memory_order_relaxed);
        fs.toneOpen.store(t.open, std::memory_order_relaxed);
        fs.toneFrac.store(t.frac, std::memory_order_relaxed);
        fs.toneLevel.store(t.level, std::memory_order_relaxed);
        fs.heardHz.store(t.heardHz, std::memory_order_relaxed);
    } else {
        fs.toneValid.store(false, std::memory_order_relaxed);
    }
}

void Hl2Backend::fdvTick()
{
    pushAudioMix();   // build 373: the safety net for any change not pushed at its source
    // ANAN fork build 1184: the diversity engine (P2Transport) is given RX1's
    // passband and shift, as the WDSP Guide asks for its estimator
    // (SetEXTANULLPassband: f_low + shift .. f_high + shift).
    // Build 1205: and the kind of its mode (the NNR model of Passband Auto).
    if (const Receiver* r0 = rx(0)) {
        const QString& md = r0->mode;
        const bool voice = md == QLatin1String("LSB") || md == QLatin1String("USB")
            || md == QLatin1String("AM") || md == QLatin1String("SAM") || md == QLatin1String("DSB")
            || md == QLatin1String("FM") || md == QLatin1String("NFM");
        const int kind = md.startsWith(QLatin1String("CW")) ? anan::AnanDiversity::kModeCw
                       : voice ? anan::AnanDiversity::kModeVoice : anan::AnanDiversity::kModeData;
        anan::AnanDiversity::instance().setPassband(r0->filterLowHz, r0->filterHighHz, rxShiftHz(*r0), kind);
    }
    // Build 375: likewise for the codec feed of the audio thread.
    m_codecFwdGainIo.store(codecSpeakerGain(), std::memory_order_relaxed);
    m_codecFwdActiveIo.store(m_metis && m_hw.hasLocalCodec() && !m_codecIoMixActive, std::memory_order_relaxed);
    // Build 380: the receiver the FTX mode has taken over (FtxState is the
    // GUI's): out of the loudspeaker mixes, and no microphone to the
    // transmitter while it is the transmitting receiver.
    {
        const int ftxSlice = ftx::FtxState::instance().sliceId;
        const int ftxDdc = ftxSlice >= 0 ? ddcForSlice(ftxSlice) : -1;
        if (ftxDdc != m_ftxDdc) {
            // Build 410: the receiver the mode gives back -- its Auto AGC
            // holds what it had until the floor has settled.
            if (m_ftxDdc >= 0 && m_ftxDdc < 2) {
                m_ananAgcHold[m_ftxDdc].start();
                m_ananAgcHoldFloor[m_ftxDdc] = std::numeric_limits<double>::quiet_NaN();
                m_ananAgcHoldStable[m_ftxDdc] = 0;
            }
            m_ftxDdc = ftxDdc;
            ananPushCodecMix();
            applyBandFilter("ftx");   // build 387: the FTX receiver's filter holds
            // Build 388: on an ANAN the filters are the transport's banks
            // (P2Transport::bankFor), not that byte -- 387 changed the wrong
            // place and the pan showed WIDE (bypass). The owner goes there,
            // and the WIDE indicator follows the same rule.
            if (m_metis && m_metis->metaObject()->indexOfMethod("setFilterOwnerRx(int)") >= 0)
                QMetaObject::invokeMethod(m_metis, "setFilterOwnerRx", Qt::QueuedConnection,
                                          Q_ARG(int, ftxDdc));
            publishWideState();
            // Build 391: the mode transmits -- no speech compressor / leveler
            // on its waveform, and a transmit filter as wide as its band.
            pushTxCompressor();
            if (const Receiver* txRx = rx(m_txDdc))
                pushTxPassband(txRx->mode);
            qCInfo(lcHl2) << "ANAN: FTX" << (ftxDdc >= 0 ? "has taken over receiver" : "released the receiver")
                          << (ftxDdc >= 0 ? ftxDdc + 1 : 0);
        }
        // Build 1165: the microphone held only while the FTX receiver is the
        // transmitting one (with the transmitter shared, the other receiver
        // keeps its microphone); the compressor follows the same rule.
        m_ftxMicHoldIo.store(ftxDdc >= 0 && ftxDdc == m_txDdc, std::memory_order_relaxed);
        ftx::FtxBridge::instance().txOwner.store(ftxDdc >= 0 && ftxDdc == m_txDdc,
                                                 std::memory_order_relaxed);   // build 1167
        // Build 391: whose I/Q the decoders take. Refreshed every tick -- a
        // receiver's DSP object is replaced when it is rebuilt.
        const Receiver* ftxRx = ftxDdc >= 0 ? rx(ftxDdc) : nullptr;
        ftx::FtxBridge::instance().iqOwner.store(ftxRx ? static_cast<const void*>(ftxRx->dsp) : nullptr,
                                                 std::memory_order_relaxed);
    }
    // Build 374: what submitTxAudio() reads off the GUI thread.
    m_micFromRadioIo.store(m_ananMicFromRadio, std::memory_order_relaxed);
    m_micGainIo.store(static_cast<float>(micSliderToLinear(m_micLevel)), std::memory_order_relaxed);

    if (m_txEngine)
        m_txEngine->setFdvTxRunning(m_fdv && m_fdv->txRunning());
    // Build 346: the TX panadapter takes the FFT AVG of the transmitting
    // receiver's panadapter (this 50 ms tick is a convenient place: an atomic
    // store, whatever changed it -- the slider, the TX receiver, a reconnect).
    if (m_metis) {
        const Receiver* txRx = rx(m_txDdc);
        static_cast<anan::P2Transport*>(m_metis)->setTxScopeAverageMs(
            txRx ? averageTimeMsForStep(txRx->panAverage) : 0);
    }
    auto& st = fdv::FdvState::instance();
    // Build 441: the receiver FreeDV decodes runs a linear-phase filter
    // (Hl2RxDsp::setLinearPhaseWanted); the one it leaves goes back to its
    // mode's phase. Followed every tick -- a rebuilt receiver has a new chain.
    {
        const Receiver* fr = (m_fdv && st.sliceId >= 0) ? rx(ddcForSlice(st.sliceId)) : nullptr;
        Hl2RxDsp* want = fr ? fr->dsp : nullptr;
        if (static_cast<const void*>(want) != m_fdvLinearDsp) {
            for (const Receiver& r : m_rx) {
                if (r.dsp && static_cast<const void*>(r.dsp) == m_fdvLinearDsp)
                    QMetaObject::invokeMethod(r.dsp, "setLinearPhaseWanted", Qt::QueuedConnection,
                                              Q_ARG(bool, false));
            }
            if (want)
                QMetaObject::invokeMethod(want, "setLinearPhaseWanted", Qt::QueuedConnection,
                                          Q_ARG(bool, true));
            m_fdvLinearDsp = want;
            qCInfo(lcHl2) << "ANAN: FreeDV receive filter" << (want ? "linear phase on receiver" : "back to the mode's phase")
                          << (want ? ddcForSlice(st.sliceId) + 1 : 0);
        }
    }
    // Build 339: FreeDV on / off on the transmitting receiver, or another
    // sub-mode -- push the transmit filter that now applies.
    {
        const int key = (st.sliceId >= 0 && ddcForSlice(st.sliceId) == m_txDdc) ? st.subMode : -1;
        if (key != m_fdvTxBandKey) {
            m_fdvTxBandKey = key;
            if (const Receiver* txRx = rx(m_txDdc))
                pushTxPassband(txRx->mode);
            pushTxCompressor();   // build 343: off for the modem signal, back on leaving
        }
    }
    // ANAN fork build 1138 (a user's log, 20.12, build 1123: the first
    // connection after the start transmitted the MICROPHONE on an RTTY macro
    // -- passband 390..2500, no "RTTY keyer waveform" -- and the next
    // connections the keyer's signal): the transmit chain is built at the
    // connection from the transmitting receiver's mode while that receiver
    // has not had the restored mode yet, and the restore that follows does not
    // pass through setSliceMode's push. Followed here: the transmitting
    // receiver in RTTY and the transmit chain not (or the reverse) -- the
    // mode, the passband, the arming, the carrier pushed once (not while
    // keyed).
    if (m_txDsp && !m_keyed) {
        if (const Receiver* txRx = rx(m_txDdc)) {
            const bool rtty = txRx->mode.compare(QLatin1String("RTTY"), Qt::CaseInsensitive) == 0;
            if (rtty != m_rttyTxIo.load(std::memory_order_relaxed)) {
                qCInfo(lcHl2) << "ANAN: the transmitting receiver is in" << txRx->mode
                              << "and the transmit chain was not set for it -- set now";
                QMetaObject::invokeMethod(m_txDsp, "setMode", Qt::QueuedConnection,
                    Q_ARG(WdspChannel::Mode, modeFromString(txRx->mode)));
                pushTxPassband(txRx->mode);
            }
        }
    }
    if (!m_fdv)
        return;
    if (st.sliceId < 0) {
        m_fdv->setRxReceiver(-1);
        st.sync = false;
        st.txActive = false;
        return;
    }
    if (!m_fdv->loaded()) {
        if (!m_fdv->load()) {
            st.engineLoaded = false;
            st.engineError = m_fdv->error();
            m_fdv->setRxReceiver(-1);
            return;
        }
    }
    st.engineLoaded = true;
    st.engineError.clear();
    m_fdv->setLibMode(fdv::fdvLibMode(st.subMode));
    m_fdv->setCallsign(st.callsign);
    m_fdv->setRxReceiver(ddcForSlice(st.sliceId));
    // End of over requested by MainWindow's PTT-off hook: stop the modulator;
    // keyed audio keeps flowing until libfdv has played the end-of-over out
    // (status txActive drops), then MainWindow releases PTT.
    if (st.eooRequested && m_fdv->txRunning() && !m_fdvStopSent) {
        m_fdvStopSent = true;
        m_fdv->txStop();
    }
    fdv::FdvEngine::Status s;
    if (m_fdv->status(&s)) {
        st.sync = s.sync != 0;
        st.snrDb = s.snrDb;
        st.freqOffsetHz = s.freqOffsetHz;
        st.txActive = m_fdv->txRunning();
        if (s.callsignSerial != st.rxCallsignSerial) {
            st.rxCallsignSerial = s.callsignSerial;
            st.rxCallsign = QString::fromLatin1(s.callsign, static_cast<int>(qstrnlen(s.callsign, sizeof s.callsign)));
        }
    }
}

// ANAN fork build 379 (a user, 14.11: "when I raise the black level the weak
// signals are gone; in Thetis this works much better").
//
// The waterfall row was ONE FFT frame, unaveraged (build 201: "FFT AVG changes
// the panadapter only"). The noise of a single frame is spread over some
// +-5 dB around its mean (a Rayleigh amplitude: about 5.6 dB standard
// deviation in dB), so a black level that hides the noise has to sit above its
// PEAKS -- and takes with them every signal that is not stronger than those
// peaks. Thetis' waterfall has an average of its own, on by default (Setup >
// Display: Waterfall averaging "Log Recursive", 120 ms): the noise shrinks to a
// narrow band around its mean, the black level can sit just above that, and a
// steady signal a few dB over the noise stays.
//
// The same here: an exponential average of the frames in dB ("log recursive":
// it also sets the noise about 2.5 dB below its power mean while a steady
// carrier keeps its level), time constant AnanUiState::wfAverageMs. The bins
// follow the NCO (a retune shifts them; the bins drawn in start from the
// frame), and a transmission starts it afresh. The frame itself is untouched:
// the AUTO attenuator and the noise line take it as before.
const std::vector<float>& Hl2Backend::waterfallSource(int ddc, const std::vector<float>& raw,
                                                      double ncoHz, double rate, bool txOnAir)
{
    const auto& ui = anan::AnanUiState::instance();
    if (ddc < 0 || ddc >= static_cast<int>(m_wfAverage.size()))
        return raw;
    WfAverage& a = m_wfAverage[static_cast<std::size_t>(ddc)];
    const std::size_t n = raw.size();
    if (!ui.wfAverage || n < 64 || rate <= 0.0) {
        a.db.clear();
        return raw;
    }
    const bool fresh = a.db.size() != n || a.rate != rate || a.tx != txOnAir || !a.clock.isValid()
                       || a.clock.elapsed() > 1000;
    const qint64 dtMs = a.clock.isValid() ? a.clock.restart() : (a.clock.start(), 0);
    if (fresh) {
        a.db = raw;
        a.rate = rate;
        a.tx = txOnAir;
        a.ncoHz = ncoHz;
        return a.db;
    }
    // Bin k is (k - n/2) * rate / n above the NCO: when the NCO goes up by d
    // bins, what was in bin k + d is now in bin k.
    const double binHz = rate / static_cast<double>(n);
    const long long d = std::llround((ncoHz - a.ncoHz) / binHz);
    if (d != 0) {
        a.ncoHz += static_cast<double>(d) * binHz;
        if (std::llabs(d) >= static_cast<long long>(n)) {
            a.db = raw;
        } else if (d > 0) {
            const auto sd = static_cast<std::size_t>(d);
            std::copy(a.db.begin() + static_cast<std::ptrdiff_t>(sd), a.db.end(), a.db.begin());
            std::copy(raw.end() - static_cast<std::ptrdiff_t>(sd), raw.end(),
                      a.db.end() - static_cast<std::ptrdiff_t>(sd));
        } else {
            const auto sd = static_cast<std::size_t>(-d);
            std::copy_backward(a.db.begin(), a.db.end() - static_cast<std::ptrdiff_t>(sd), a.db.end());
            std::copy(raw.begin(), raw.begin() + static_cast<std::ptrdiff_t>(sd), a.db.begin());
        }
    }
    const double tau = static_cast<double>(std::clamp(ui.wfAverageMs, 20, 1000));
    const float alpha = static_cast<float>(
        1.0 - std::exp(-static_cast<double>(std::clamp<qint64>(dtMs, 1, 1000)) / tau));
    for (std::size_t k = 0; k < n; ++k) {
        const float v = raw[k];
        if (std::isfinite(v))
            a.db[k] += alpha * (v - a.db[k]);
    }
    return a.db;
}

void Hl2Backend::pushAudioMix()
{
    if (!m_audioMixer)
        return;
    Hl2AudioMixer::Params p;
    bool anyInMix = false;
    for (std::size_t i = 0; i < m_rx.size() && i < static_cast<std::size_t>(Hl2AudioMixer::kMaxReceivers); ++i) {
        const Receiver& r = m_rx[i];
        // Build 380: nor the receiver the FTX mode has taken over -- its
        // audio is the decoders', not the loudspeaker's.
        if (!r.dsp || r.audioMuted || r.txMuted || static_cast<int>(i) == m_ftxDdc) {   // build 881
            if (r.dsp && !p.silenceClock)
                p.silenceClock = r.dsp;   // build 393, dropped below if anything is in the mix
            continue;
        }
        anyInMix = true;
        p.dsp[i] = r.dsp;
        p.gain[i] = r.audioGain;
        p.pan[i] = r.audioPanPercent;
    }
    // Build 513: the sub receivers, each a contributor of its own with its
    // own fader and balance (see subInMix).
    for (int o = 0; o < kSplitOwners && o < Hl2AudioMixer::kSubSlots; ++o) {
        const SplitVfo* sp = nullptr;
        const Receiver* owner = subInMix(o, &sp);
        if (!owner)
            continue;
        const auto slot = static_cast<std::size_t>(Hl2AudioMixer::kMaxReceivers + o);
        p.dsp[slot] = owner->dsp;
        p.gain[slot] = sp->gain;
        p.pan[slot] = sp->panPercent;
    }
    // The same test mixReceiverAudio() makes for the FreeDV receiver.
    const int fdvSlice = fdv::FdvState::instance().sliceId;
    if (m_fdv && fdvSlice >= 0)
        p.fdvReceiver = m_fdv->loaded() ? m_fdv->rxReceiver() : ddcForSlice(fdvSlice);
    if (anyInMix)
        p.silenceClock = nullptr;
    p.live = pcmLive() && isConnected();
    m_audioMixer->setParams(p);
}

void Hl2Backend::fdvDecodeForMixer(int ddc, const std::vector<float>& pcm)
{
    // As in mixReceiverAudio(): libfdv's decoded speech replaces the modem
    // signal; without libfdv the receiver is silent rather than hissing.
    std::vector<float> speech = pcm;
    if (m_fdv && m_fdv->loaded())
        m_fdv->processRx(speech);
    else
        std::fill(speech.begin(), speech.end(), 0.0f);
    if (!m_audioMixer)
        return;
    QMetaObject::invokeMethod(m_audioMixer, [mixer = m_audioMixer, ddc, block = std::move(speech)] {
        mixer->decodedAudio(ddc, block);
    }, Qt::QueuedConnection);
}

void Hl2Backend::mixReceiverAudio(int ddc, const std::vector<float>& pcm)
{
    // ANAN-100D port: FDV -- this receiver's USB audio is the modem signal;
    // what goes on to the mix is libfdv's decoded speech.
    // Without libfdv the receiver stays silent rather than playing the raw
    // modem hiss -- the FDV applet shows why.
    const int fdvSlice = fdv::FdvState::instance().sliceId;
    if (!m_fdvInMix && m_fdv && fdvSlice >= 0
        && (m_fdv->loaded() ? m_fdv->rxReceiver() == ddc : ddcForSlice(fdvSlice) == ddc)) {
        std::vector<float> speech = pcm;
        if (m_fdv->loaded())
            m_fdv->processRx(speech);
        else
            std::fill(speech.begin(), speech.end(), 0.0f);
        m_fdvInMix = true;
        mixReceiverAudio(ddc, speech);
        m_fdvInMix = false;
        return;
    }
    // ANAN-100D port: receive-audio diagnostic (blocks in, peak, gates).
    ++m_audioDiagCalls;
    for (float s : pcm)
        m_audioDiagPeak = std::max(m_audioDiagPeak, std::abs(s));
    if (m_rxAudioMuted || !rx(ddc) || rx(ddc)->audioMuted)
        ++m_audioDiagDropped;
    if (!m_audioDiagClock.isValid()) {
        m_audioDiagClock.start();
    } else if (m_audioDiagClock.elapsed() >= 5000) {
        const Receiver* r0 = rx(ddc);
        qCInfo(lcHl2).nospace()
            << "RX audio diag: " << m_audioDiagCalls << " blocks, " << m_audioDiagDropped
            << " dropped by mute, peak " << m_audioDiagPeak << ", rxMuted=" << m_rxAudioMuted
            << " sliceMuted=" << (r0 ? r0->audioMuted : true)
            << " gain=" << (r0 ? r0->audioGain : -1.0f)
            << " mode=" << (r0 ? r0->mode : QString())
            << " connected=" << m_connected;
        m_audioDiagClock.restart();
        m_audioDiagCalls = m_audioDiagDropped = 0;
        m_audioDiagPeak = 0.0f;
    }
    // Gated on m_rxAudioMuted, the same flag the demodulator mute uses (#5497),
    // so the post-unkey hold is a gap in audioFrameReady() rather than zeros,
    // and blocks in flight at key-down are dropped. The TX audio monitor
    // exception is carried by the flag (applyKeying() never sets it with the
    // monitor on); this is the only emitter of audioFrameReady(), which feeds
    // the engine's output capture. At most one zero-filled block may pass at
    // the end of the hold (flag clears here, unmute is queued to the DSP).
    if (m_rxAudioMuted) {
        for (auto& sq : m_mixPendingSub)   // build 513: nor a sub receiver's block queued ahead of this one
            sq.clear();
        return;
    }
    const Receiver* r = rx(ddc);
    if (!r || r->audioMuted || r->txMuted || ddc == m_ftxDdc)   // build 380: FTX has this receiver; 881
        return;   // not queued at all: a muted receiver must not accumulate

    if (m_mixPending.size() != m_rx.size())
        m_mixPending.resize(m_rx.size());
    auto& q = m_mixPending[static_cast<std::size_t>(ddc)];
    q.insert(q.end(), pcm.begin(), pcm.end());

    // FAST PATH. One unmuted receiver at unity gain and centre balance is not a
    // mix, and making it walk the summing code below would add a copy and a
    // clamp to the single-slice case that has been on the air for weeks.
    //
    // The gain/pan test is part of the condition, not an afterthought: taking
    // this path with a non-unity level would silently ignore the operator's
    // fader whenever only one slice happened to be open.
    int contributors = 0;
    for (const Receiver& other : m_rx)
        if (other.dsp && !other.audioMuted && !other.txMuted)   // build 881
            ++contributors;
    for (int o = 0; o < kSplitOwners; ++o)   // build 513: a sub receiver is one too
        if (subInMix(o))
            ++contributors;
    if (contributors <= 1 && r->audioGain == 1.0f
        && r->audioPanPercent == kAudioPanCentre) {
        // The queue was empty before the insert above, so it holds exactly the
        // block we were handed: emit that directly. This is the steady state and
        // the reason the fast path exists — no remix or clamp. The PCM
        // adapter takes an owning copy for queued consumers.
        if (q.size() == pcm.size()) {
            publishLegacyAudio(floatBytes(pcm));
            forwardSpeakerAudioToCodec(pcm);
            q.clear();
            return;
        }
        // Entering the single-receiver path with residue left by the
        // min()-aligned drain: flush the whole queue rather than dropping it,
        // or muting a slice glitches the other. Residue is always whole stereo
        // frames.
        m_mixAccum.assign(q.cbegin(), q.cend());
        q.clear();
        publishLegacyAudio(floatBytes(m_mixAccum));
        forwardSpeakerAudioToCodec(m_mixAccum);
        return;
    }

    // Drain as much as EVERY contributor can supply. The receivers share an
    // input clock (one EP6 packet feeds them all) so they run in near-lockstep,
    // but WDSP's worker is asynchronous and their blocks do not arrive together.
    // Mixing min() keeps the sum sample-aligned rather than smearing one
    // receiver's block across another's.
    std::size_t n = std::numeric_limits<std::size_t>::max();
    std::size_t deepest = 0;
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        if (!m_rx[i].dsp || m_rx[i].audioMuted || m_rx[i].txMuted)   // build 881
            continue;
        n = std::min(n, m_mixPending[i].size());
        deepest = std::max(deepest, m_mixPending[i].size());
    }
    if (n == std::numeric_limits<std::size_t>::max())
        return;

    // STARVATION GUARD. Without this, one receiver whose DSP stalls holds min()
    // at zero and the radio goes SILENT — every other receiver included. That is
    // strictly worse than the fault it is reacting to, so past the cap the
    // laggard is mixed as silence and the rest stay audible.
    if (n == 0) {
        if (deepest < kMixStarvationSamples)
            return;               // still within normal jitter; wait for it
        n = deepest - kMixStarvationSamples;
        if (n == 0)
            return;
    }

    // Drain a whole number of STEREO FRAMES. The stream is interleaved L,R, so
    // an odd sample count would swap the channels of everything after it — and
    // it stays swapped, because the offset carries into the next block.
    n &= ~std::size_t{1};
    if (n == 0)
        return;

    m_mixAccum.assign(n, 0.0f);
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        const Receiver& src_rx = m_rx[i];
        if (!src_rx.dsp || src_rx.audioMuted || src_rx.txMuted)   // build 881
            continue;
        auto& src = m_mixPending[i];
        const std::size_t take = std::min(n, src.size()) & ~std::size_t{1};

        // Balance is a BALANCE, not a constant-power pan: centre leaves both
        // channels at unity rather than dipping them by 3 dB, so moving the
        // control off centre only ever attenuates the side you moved away from.
        // That matches what the operator expects of the Flex control this
        // mirrors, and keeps a centred slice bit-identical to no processing.
        const float g = src_rx.audioGain;
        const int p = src_rx.audioPanPercent;
        const float lw = g * (p <= kAudioPanCentre
                                  ? 1.0f
                                  : static_cast<float>(100 - p) / kAudioPanCentre);
        const float rw = g * (p >= kAudioPanCentre
                                  ? 1.0f
                                  : static_cast<float>(p) / kAudioPanCentre);

        for (std::size_t k = 0; k + 1 < take; k += 2) {
            m_mixAccum[k]     += src[k]     * lw;
            m_mixAccum[k + 1] += src[k + 1] * rw;
        }
        src.erase(src.begin(), src.begin() + static_cast<std::ptrdiff_t>(take));
    }
    // Build 513: the sub receivers, with what they have (they did not take
    // part in n: their blocks come just ahead of their receiver's), each with
    // its own fader and balance.
    for (int o = 0; o < kSplitOwners; ++o) {
        auto& src = m_mixPendingSub[static_cast<std::size_t>(o)];
        const SplitVfo* sp = nullptr;
        if (!subInMix(o, &sp)) {
            src.clear();
            continue;
        }
        const std::size_t take = std::min(n, src.size()) & ~std::size_t{1};
        const float g = sp->gain;
        const int p = sp->panPercent;
        const float lw = g * (p <= kAudioPanCentre
                                  ? 1.0f
                                  : static_cast<float>(100 - p) / kAudioPanCentre);
        const float rw = g * (p >= kAudioPanCentre
                                  ? 1.0f
                                  : static_cast<float>(p) / kAudioPanCentre);
        for (std::size_t k = 0; k + 1 < take; k += 2) {
            m_mixAccum[k]     += src[k]     * lw;
            m_mixAccum[k + 1] += src[k + 1] * rw;
        }
        src.erase(src.begin(), src.begin() + static_cast<std::ptrdiff_t>(take));
    }

    // Clamp rather than scale by 1/N. Dividing would make every slice quieter
    // the moment a second one is opened, which an operator reads as the radio
    // going deaf; clamping leaves a single slice at exactly the level it had
    // and only costs headroom when several loud slices genuinely coincide.
    for (float& s : m_mixAccum)
        s = std::clamp(s, -kMixCeiling, kMixCeiling);

    publishLegacyAudio(floatBytes(m_mixAccum));
    forwardSpeakerAudioToCodec(m_mixAccum);
}

// Build 513: the receiver whose sub receiver ownerUi is in the loudspeaker
// mix, or null -- the sub receiver runs, and its receiver is there, not muted
// (the mute is the pair's) and not taken by FTX. *spOut: the sub receiver.
const Hl2Backend::Receiver* Hl2Backend::subInMix(int ownerUi, const SplitVfo** spOut) const
{
    const SplitVfo* sp = splitOfOwner(ownerUi);
    if (!sp)
        return nullptr;
    const int ddc = ddcForSlice(ownerUi);
    const Receiver* r = rx(ddc);
    if (!r || !r->dsp || r->audioMuted || r->txMuted || ddc == m_ftxDdc)   // build 881
        return nullptr;
    if (spOut)
        *spOut = sp;
    return r;
}

// Build 513: a block of sub receiver ownerUi for the GUI-thread mixer (the
// old path, mixReceiverAudio): queued only -- its receiver's block, which
// follows it, makes the mix.
void Hl2Backend::mixSubAudio(int ownerUi, const std::vector<float>& pcm)
{
    if (ownerUi < 0 || ownerUi >= kSplitOwners)
        return;
    auto& q = m_mixPendingSub[static_cast<std::size_t>(ownerUi)];
    if (m_rxAudioMuted || !subInMix(ownerUi)) {
        q.clear();
        return;
    }
    q.insert(q.end(), pcm.begin(), pcm.end() - static_cast<std::ptrdiff_t>(pcm.size() & 1));
    constexpr std::size_t kCap = 8 * kMixStarvationSamples;
    if (q.size() > kCap)
        q.erase(q.begin(), q.begin() + static_cast<std::ptrdiff_t>((q.size() - kCap + 1) & ~std::size_t{1}));
}

void Hl2Backend::releaseReceiverDsps()
{
    // WITHDRAW EVERY CHAIN FIRST, then destroy them — same order, and same reason,
    // as removePanadapter(). Collect and null the pointers, publish the now-empty
    // list (blocking, so the I/O thread has stopped feeding them when it returns),
    // and only then post the destruction.
    std::vector<Hl2RxDsp*> doomed;
    doomed.reserve(m_rx.size());
    // Indexed rather than ranged, because the S-meter withdrawal below needs the
    // DDC index to find the receiver's UI NUMBER, and m_rx is indexed by DDC.
    for (std::size_t k = 0; k < m_rx.size(); ++k) {
        Receiver& r = m_rx[k];
        // Build identity belongs to the retiring DSP, not the state copied on reconnect.
        r.dspBuildInFlight = false;
        r.dspBuildGeneration = 0;
        if (!r.dsp)
            continue;
        // Withdraw its S-meter: a non-null dsp means openReceiverDsp() declared
        // one. Not redundant with MeterModel::clear(), which only runs on
        // disconnected(); superseded and failed-socket teardowns never emit it.
        // By UI number from the map (the ddc<->ui identity is not an invariant).
        if (const Hl2ReceiverIds* ids = m_ids.byDdc(static_cast<int>(k))) {
            withdrawSliceLevelMeter(ids->uiNumber);
        }
        doomed.push_back(r.dsp);
        r.dsp = nullptr;
    }
    publishIoDsps();
    for (Hl2RxDsp* d : doomed) {
        // The DSP lives on the I/O thread and owns a WDSP channel plus an FFTW
        // plan. deleteLater() posts the destruction to that thread's event loop,
        // which is the only thread allowed to close the channel -- destroying it
        // from here would release a WDSP channel id from the wrong thread while
        // processIqBlock could still be running.
        //
        // Disconnected as well, so its own outputs stop arriving; the withdrawal
        // above is what stops the fan-out reaching it.
        d->disconnect(this);
        d->deleteLater();
    }
    // The mix buffers describe the set that just went away.
    m_mixAccum.clear();
    m_mixPending.clear();
    for (auto& q : m_mixPendingSub)   // build 513
        q.clear();
    // The DSP-dependent half of the index map is no longer true. The DDC and UI
    // numbers stay, because those are ours and outlive any DSP.
    for (const auto& ids : m_ids.all()) {
        if (auto* m = m_ids.mutableByDdc(ids.ddcIndex)) {
            m->dspChannel = -1;
            m->analyzerId = -1;
        }
    }
}

void Hl2Backend::tearDownReceivers()
{
    invalidateTxDspConfiguration();
    releaseReceiverDsps();   // already withdrew every chain from the sample path
    m_rx.clear();
    publishIoDsps();         // and now the list is empty, not merely all-null
    m_ids.clear();
}

void Hl2Backend::withdrawIoDsps()
{
    publishIoDspList({});
}

void Hl2Backend::publishIoDsps()
{
    std::vector<Hl2RxDsp*> next;
    next.reserve(m_rx.size());
    for (const Receiver& r : m_rx)
        next.push_back(r.dsp);
    publishIoDspList(std::move(next));
}

void Hl2Backend::publishIoDspList(std::vector<Hl2RxDsp*> next)
{
    // m_metis is the handle onto the I/O thread's event loop — it is the object
    // that lives there (m_ioThread itself does not; a QThread has the affinity of
    // the thread that CREATED it, which is this one).
    if (m_metis && m_ioThread && m_ioThread->isRunning()
        && QThread::currentThread() != m_ioThread) {
        QMetaObject::invokeMethod(m_metis, [this, next] { m_ioDsps = next; },
                                  Qt::BlockingQueuedConnection);
        return;
    }
    // No I/O thread to hand it to: before it starts, after it is joined, or when
    // already on it. Nothing is reading m_ioDsps in any of those, and a blocking
    // invoke into a dead event loop — or into one's own — hangs forever.
    m_ioDsps = next;
}

Hl2Backend::~Hl2Backend()
{
    // Build 608: the text keyer's thread stops first (its last key-up posts
    // to the radio link, which still exists here).
    m_cwTextKeyer.reset();
    // Join the build thread before the I/O thread it posts to, so finished
    // channels are installed or destroyed by their owning thread. Blocks for
    // an in-flight OpenChannel (WDSP opens cannot be cancelled).
    if (m_dspBuildThread) {
        m_dspBuildThread->quit();
        m_dspBuildThread->wait();
    }
    if (m_ioThread) {
        // Stop the wire on its own thread and wait: a queued stop() would never
        // run after quit(). Blocks on the GUI thread for an in-flight DSP build
        // (docs/HERMES.md §22.4); beginDspSetup()'s QPointer relies on this.
        if (m_metis)
            QMetaObject::invokeMethod(m_metis, "stop", Qt::BlockingQueuedConnection);
        m_ioThread->quit();
        m_ioThread->wait();
    } else if (m_metis) {
        QMetaObject::invokeMethod(m_metis, "stop");
    }
    // Build 373: the audio thread after the I/O thread (which feeds it).
    if (m_audioThread) {
        m_audioThread->quit();
        m_audioThread->wait();
    }
    delete m_audioMixer;
    m_audioMixer = nullptr;
    // The transmit thread after the I/O thread (which posts mic packets to
    // it) and before the transport it sends through is deleted.
    if (m_txThread) {
        m_txThread->quit();
        m_txThread->wait();
    }
    delete m_txEngine;
    m_txEngine = nullptr;
    // Safe now: the thread is joined, so nothing can be running in any of them.
    // The receivers are deleted OUTRIGHT rather than through tearDownReceivers():
    // that posts deleteLater() to the I/O thread's event loop, which has already
    // ended here, so the DSP chains would leak along with their WDSP channel ids.
    for (Receiver& r : m_rx)
        delete r.dsp;
    m_rx.clear();
    m_ioDsps.clear();   // the thread that read this is joined; plain clear is safe
    m_ids.clear();
    delete m_txDsp;
    delete m_metis;
    // After both joins, so nothing can be posting to it.
    delete m_dspBuildContext;
}

QObject* Hl2Backend::ananTransport() const
{
    return m_metis;
}

anan::AnanPureSignal* Hl2Backend::pureSignal() const
{
    return m_ps;
}

AetherSDR::WidebandConverterView widebandConverterViewRecord() noexcept
{
    AetherSDR::WidebandConverterView wide;
    // The converter's numbers and not a display choice: 76.8 MHz is
    // hermeslite_core.v's CLK_FREQ, so the view spans DC..38.4 MHz, and 2048 is
    // the depth of the capture FIFO the gateware drains four datagrams at a
    // time.
    wide.sampleRateHz = kAdcSampleRateHz;
    wide.blockSamples = kEp4BlockSamples;
    // MUST match the namespace in extensionNamespaces and the verb string
    // invokeExtension() compares against. wideband_converter_view_test asserts
    // exactly that, because nothing else would notice until an operator did.
    wide.frameNamespace = QStringLiteral("hl2");
    wide.frameVerb = QStringLiteral("bandscope.frame");
    return wide;
}

// Build 302: the capability record from its inputs, so the record can also
// be had with no backend (presumedCapabilities).
RadioCapabilities Hl2Backend::capabilities() const
{
    CapsInputs in{m_dbRef, ananTraits()};
    in.receiverCeiling = m_connected ? receiverCeiling() : std::max(1, m_ids.size());
    in.iqRates = iqRates();
    in.tuningMinHz = m_tuningMinHz;
    in.tuningMaxHz = m_tuningMaxHz;
    in.txAllowed = m_txAllowed;
    return buildCapabilities(in);
}

// ANAN fork build 302 (operator, 11.11: "before the radio is connected the
// screen shows buttons and elements foreign to our radio -- Flex's"). This
// fork drives openHPSDR radios only, so the UI is theirs from the start: the
// record a backend would declare before it connects (the default board, the
// level references the constructor sets, every IQ rate, transmit as the
// constructor decides it). RadioModel serves it while nothing is connected.
RadioCapabilities Hl2Backend::presumedCapabilities()
{
    static const RadioCapabilities caps = [] {
        Hl2DbReference ref;
        ref.setDefaultFullScaleDbm(10.0);
        ref.setAgcFollowsGain(false);
        ref.setExtraAgcCeilingDb(40.0);
        ref.setDisplayFollowsGain(false);
        ref.setLnaGainDb(0.0);
        CapsInputs in{ref, anan::modelTraits(anan::AnanModel::Anan100D)};
        in.receiverCeiling = 1;
        in.iqRates = std::span<const int>(kAnanIqSampleRatesHz);
        in.tuningMinHz = kAnanTuningMinHz;
        in.tuningMaxHz = kAnanTuningMaxHz;
        const bool automation = qEnvironmentVariableIsSet("AETHER_AUTOMATION");
        in.txAllowed = !automation || qEnvironmentVariableIsSet("AETHER_AUTOMATION_ALLOW_TX")
                       || AutomationBridgeSettings::txAllowed();
        return buildCapabilities(in);
    }();
    return caps;
}

RadioCapabilities Hl2Backend::buildCapabilities(const CapsInputs& in)
{
    RadioCapabilities c;
    c.broadcastFmReceive = std::nullopt;
    c.canReboot = false;
    c.hasRemoteOnControl = false;
    c.canUpgradeFirmware = false;
    c.hasSmartLink = false;
    c.hasLicenseInfo = false;
    c.hasClientNetworkConfig = false;
    c.hasFlexControlIntegration = false;
    c.hasAudioCompression = false;
    // ANAN fork build 1065: Radio Setup -> Filters sets the receive filter's
    // length (Voice and CW; requestRadioSetup()).
    c.hasSharpFilters = true;
    RadioSetupControl setup;
    setup.fields.insert(RadioSetupField::SharpnessLevel);
    setup.fields.insert(RadioSetupField::SharpnessAuto);
    c.radioSetupControl = setup;
    c.usesVita49Transport = false;
    c.hasNetworkConfigurationReadback = false;
    c.hasPrivateIpConnectionPolicy = false;
    c.txPowerBands = {};
    c.declaredBandRanges = {};
    c.family = QStringLiteral("anan");
    c.panDisplayControl = PanDisplayControl{{PanDisplayField::Geometry, PanDisplayField::RfGain,
        PanDisplayField::FrameRate, PanDisplayField::Average, PanDisplayField::WeightedAverage},
        {PanGeometryComponent::Center, PanGeometryComponent::Bandwidth}};
    c.panLifecycleControl = PanLifecycleControl{PanLifecycleControl::Creation::Native,
        {PanLifecycleAction::Create, PanLifecycleAction::Remove}};
    // setTune() is the built-in test tone at ZERO offset — a single carrier
    // exactly on the TX NCO. Nothing here can produce a second tone.
    c.twoToneGenerator = std::nullopt;
    c.firmwareUpdateSource = std::nullopt;  // gateware number; no published list covers it.
    c.manufacturer = QStringLiteral("Apache Labs");
    c.model = QString::fromLatin1(in.traits.key);
    // No repeater duplex and no tone encode, although the TXA build keys FM:
    // hasFmRepeaterOffset defaults true and this backend overrides no
    // repeater-offset setter, and no tone control reaches TXA's CTCSS encoder,
    // which WdspChannel::open() forces off. Simplex FM without a tone.
    c.hasFmRepeaterOffset = false;
    c.fmTonePresentation = FmTonePresentation::Hidden;
    c.fmDtcsCodes = {};
    // The ceiling, not the running count, so "Add Panadapter" can be offered:
    // the board's discovery byte 0x13 capped by the link budget at the current
    // span (it falls when zooming out).
    const int ceiling = in.receiverCeiling;
    c.canCreateSlices = false;
    c.maxSlices = ceiling;
    c.maxPanadapters = ceiling;
    for (const int rate : in.iqRates)
        c.sampleRatesHz.append(rate);
    PanSpanModel span;
    // The span is the sample rate: spectrum is computed from raw IQ, so no pan
    // narrower than 48 kHz exists. Zoom requests snap to these rates
    // (nearestIqSampleRateHz). #5223 is the RFC for sub-window display.
    span.followsSampleRate = true;
    // One span for the whole radio: ccConfig carries a single sample-rate field
    // (C1[1:0]) beside the receiver count (C4), so changing one pan's span
    // rebuilds every receiver (applyPanBandwidth). Hence
    // receivePanBandwidthControl is nullopt, and receiverCeiling() falls as the
    // span widens (shared 100BASE-T budget).
    span.radioWide = true;
    c.panSpanModel = span;

    PanAmplitudeModel amplitude;
    // The Y axis is dBFS under a dBm label. Hl2DbReference::fullScaleDbm (+3
    // dBm) is derived from the AD9866 datasheet and input network, not measured
    // per unit, and isCalibrated() stays false until setFullScaleDbm() is
    // called (nothing in src/ does). Relative levels are consistent; absolute
    // levels must not be compared, spotted or thresholded.
    amplitude.calibratedDbm = in.dbRef.isCalibrated();
    // Bins are absolute dBFS computed on this host, shifted only by
    // in.dbRef.offsetDb() (the LNA reference, which never follows m_refLevel),
    // and passed through RadioModel::onBackendSpectrumFrame untouched, so
    // SpectrumWidget's noise-floor auto-adjust converges without a dBm range
    // echo. See PanAmplitudeModel::binsAbsolute.
    amplitude.binsAbsolute = true;
    // No register holds a display range and nothing reports one: the client
    // is the only memory the operator's dBm range has.
    amplitude.clientPersistsDbmRange = true;
    c.panAmplitude = amplitude;

    // radioOwnsDbmScale is not declared: this radio cannot be commanded a dBm
    // range, so it would be false, but declaring that is its own change.
    // binsAbsolute already keeps noiseFloorAutoAdjustAllowed() open (bench run
    // d101: the loop settles, 0.307 dB in 74 s quiescent).
    // Tuning range: the AD9866 samples at 76.8 MHz, so the first Nyquist zone is
    // DC to 38.4 MHz; below 100 kHz the input transformer rolls off.
    c.tuningMinHz = in.tuningMinHz;
    c.tuningMaxHz = in.tuningMaxHz;
    c.sliceFrequencyControl = {SliceFrequencyControl::Authority::Engine,
                               static_cast<int>(in.tuningMinHz), static_cast<int>(in.tuningMaxHz)};
    // Modes the headless receive path accepts. ModelReceiveControlTarget checks
    // both the requested mode and the slice's observed mode against this list,
    // so every mode publishedModeStrings() offers must be here (including DSB,
    // CWL, and FM, which demodulates but with default 5 kHz deviation and AGC
    // cleared). No alias spellings: slices hold canonical modes
    // and an alias request would wedge "request.conflict" (control_receive_test
    // asserts canonicalOfferedMode(m) == m). WBFM/WFM and DRM stay off.
    c.receiveModeControl = ReceiveModeControl{SliceFrequencyControl::Authority::Engine,
        {QStringLiteral("USB"), QStringLiteral("LSB"), QStringLiteral("DSB"),
         QStringLiteral("DIGU"), QStringLiteral("DIGL"), QStringLiteral("AM"),
         QStringLiteral("SAM"), QStringLiteral("CW"), QStringLiteral("CWL"),
         QStringLiteral("FM"), QStringLiteral("RTTY")}};   // RTTY: build 1104
    // Conservative carrier-relative subdomains of the existing WDSP passband.
    c.receiveFilterControl = ReceiveFilterControl{SliceFrequencyControl::Authority::Engine, {
        {QStringLiteral("USB"), 0, 11990, 10, 12000, 10, 12000},
        {QStringLiteral("DIGU"), 0, 11990, 10, 12000, 10, 12000},
        {QStringLiteral("LSB"), -12000, -10, -11990, 0, 10, 12000},
        {QStringLiteral("DIGL"), -12000, -10, -11990, 0, 10, 12000},
        {QStringLiteral("AM"), -12000, -10, 10, 12000, 20, 24000},
        {QStringLiteral("SAM"), -12000, -10, 10, 12000, 20, 24000}}};
    c.receiveAudioControl = ReceiveAudioControl{SliceFrequencyControl::Authority::Engine};
    c.receiveAudioExport = std::nullopt; // native DAX export not qualified for this backend
    c.dspParameterReset = std::nullopt;
    c.receivePanCenterControl = ReceivePanRangeControl{SliceFrequencyControl::Authority::Engine,
                                                      100'000, 38'400'000};
    c.receivePanBandwidthControl = std::nullopt; // radio-wide rate can retire other receivers
    // Power class for every forward-power gauge, via the band-table seam
    // (RadioModel::refreshTxPowerLimit; TxApplet scales from a non-empty
    // table). One band: the HL2 is rated 5 W on all HF bands (HL2 wiki FAQ).
    // The +17 dBm RF1 instrumentation output is hardware-selected with no
    // readback, so it is not described.
    // ANAN-100D: 100 W rated (Apache Labs), all HF bands and 6 m.
    c.txPowerBands = {TxPowerBand{c.tuningMinHz, c.tuningMaxHz,
                                  100.0}};
    // Reported from the gate, not hardcoded: the engine's TX guard keys off this,
    // so a build with transmit disabled must look RX-only from above the seam.
    c.canTransmit = in.txAllowed;
    // Modes this radio demodulates but does not modulate. SAM is a receive
    // detector (TXA would send plain AM), WDSP TX has no WBFM mode, and there
    // is no DRM encoder. Both spellings of an alias are listed because
    // refuseKeyInReceiveOnlyMode() compares the slice's string. The list also
    // refuses TUNE in these modes: it has no per-activity granularity.
    // Build 1104 made RTTY receive-only; build 1109 transmits it (RttyTx).
    c.receiveOnlyModes = {QStringLiteral("SAM"),  QStringLiteral("WBFM"),
                          QStringLiteral("WFM"),  QStringLiteral("DRM")};
    // AM, DSB and FM (NFM is the same TXA mode) are modulated by the TXA build
    // only. The phasing modulator only distinguishes sidebands and would send
    // them as USB, so that build keeps refusing them.
    if (!AETHER_HL2_TX_TXA) {
        c.receiveOnlyModes << QStringLiteral("AM")  << QStringLiteral("DSB")
                           << QStringLiteral("FM")  << QStringLiteral("NFM");
    }
    c.hostModulates = true;
    // Same tap, same seam — see RadioCapabilities::takesTxAudioOverSeam.
    c.takesTxAudioOverSeam = true;             // PC runs the modulator; no on-radio mic jacks
    // ptt_resp is cw_on | ext_ptt (control.v:456): it never follows host MOX, so
    // the command edge stays the keyed edge for our own keying and the readback is
    // declared as an observation of the radio's own inputs only.
    c.hasRadioPttReadback = false;
    c.radioPttObservation = RadioCapabilities::RadioPttObservation{};
    c.txPowerMaxWatts = 0.0;            // uncalibrated; see the oracle on power counts
    // HL2 publishes an instantaneous directional estimate; preserve the
    // established client-side PEP response above the backend seam.
    // ANAN-100D port: the radio's forward power is peak-detected already;
    // the TX gauges show it as sent (operator, 31.10).
    c.forwardPowerRequiresSmoothing = false;
    // Drive here is OPERATOR INTENT, not a readback (#5518). setTxPower() records
    // the requested percent before the transmit gate and applyDrive() holds the
    // drive register at 0 while !in.txAllowed, so TransmitModel::rfPower() can read
    // 100 with no RF leaving the radio. Consumers that act on drive must see that
    // distinction rather than infer applied power from a request.
    c.transmitDriveControl = RadioCapabilities::TransmitDriveControl{
        SliceFrequencyControl::Authority::Engine, /*tunePowerAppliesLive=*/true};
    c.hasRadioDialLock = false;
    c.hasTuner = false;
    c.hasTunerMemories = false;
    c.hasAmplifier = false;
    c.hasExtendedDsp = false;
    // Both moot while hasRadioSideDsp is false — the host runs every filter
    // this radio has — but stated rather than defaulted, per the struct's
    // "a backend that omits one silently declares it absent" rule.
    c.hasLmsNoiseFilters = false;
    // THE EXCEPTION, like the blanker below: WDSP's CW peaking filter runs on
    // this host (setSliceApf), so the APF row is a working control here even
    // though the radio has no firmware DSP at all.
    c.hasAudioPeakingFilter = true;
    c.hasManualNotch = false;
    c.hasTransmitFrequencyCheck = false;
    c.hasDdcPanEdgeRolloff = false;
    // The panadapter is averaged here, in Hl2Spectrum, per the operator's FFT
    // AVG (setPanAverage). SpectrumWidget skips its own fixed SMOOTH_ALPHA EMA
    // while this is set, so the two never stack (RFC #5782). The client keeps
    // the setting per radio: Hl2Spectrum starts at none on every connect.
    c.backendPanAveraging = BackendPanAveraging{kMsPerAverageStep, true, {}, {}};
    // The pan's frame rate is paced on this host and the radio stores no
    // display state: the client is the only memory FFT FPS has.
    c.panFrameRateShaping = PanFrameRateShaping{/*clientPersistsFrameRate*/ true};
    // Likewise the waterfall rate: no register holds it.
    c.panWaterfallRateShaping =
        PanWaterfallRateShaping{/*clientPersistsWaterfallRate*/ true};
    // No band/segment zoom: this backend vends no command plane at all, so
    // `display pan set ... band_zoom=` is dropped inside RadioModel::sendCmd.
    // Declaring absence is what makes the control refuse rather than lie.
    c.panZoomModes = std::nullopt;
    // The one member of the noise family that is NOT moot here. WDSP's ANB runs
    // on this host, on the raw IQ, ahead of the demodulator — the same
    // arrangement as the manual notch and for the same reason (oracle addendum
    // 3 §B4: the HL2 carries no DSP). NR and ANF are left off because they are
    // not implemented, not because they could not be.
    c.hasHostNoiseBlanker = true;
    // ANAN port: WDSP's automatic notch (ANF) runs on this host as well, so the
    // slice's ANF button drives something real (setSliceAnf). NR stays off.
    c.hasHostAutoNotch = true;
    // Squelch is host-side too, per mode family: FM on WDSP's fmsq, AM/SAM/DSB/
    // LSB/USB on the level squelch amsq (WdspChannel::setSquelch()). CW and the
    // data modes have no stage, so this is false, stated explicitly: the client
    // then disables SQL there instead of showing a button wired to nothing.
    c.hasModeIndependentSquelch = false;
    // amsq's gate on the pan axis. Every term is a dB offset from the same IQ:
    // the LNA referral and the pan's LNA offset cancel, leaving a constant. FM
    // (fmsq, a noise-quieting gate) has no dB place, so only amsq's modes are
    // listed. No Auto SQL: amsq reads the passband, the pan per-bin noise.
    {
        SquelchLevelScale sql;
        sql.dbPerStep = WdspChannel::kLevelSquelchDbPerStep;
        sql.offsetDb = WdspChannel::kLevelSquelchBaseDbfs + in.dbRef.levelSquelchOffsetDb()
                       + in.dbRef.offsetDb() + Hl2Spectrum::kToneGainDb;
        for (const QString& mode : publishedModeStrings()) {
            if (WdspChannel::squelchStageFor(modeFromString(mode))
                == WdspChannel::SquelchStage::Level) {
                sql.modes << mode;
            }
        }
        sql.autoSquelch = false;
        c.squelchLevelScale = sql;
    }
    // The 76.8 MHz NCO scale is a localparam in the bitstream and nothing in the
    // HPSDR map can be told the crystal's real error — so the correction is ours
    // or it does not happen. See Hl2FreqCal for the derivation.
    c.hostFrequencyCalibration = true;
    // Not yet measured/calibrated for this radio -- see
    // RadioCapabilities::hostDroopCalibration's own comment on why "false"
    // here is not a claim the HL2's DDC has no droop, only that nothing has
    // characterised or corrected one.
    c.hostDroopCalibration = false;
    // Declared because invokeExtension() now implements it (freqcal.get / .set /
    // .set_live). This field is the handshake a client pre-checks before issuing
    // an extension call, so leaving it empty while the verbs work would report
    // the opposite of the truth.
    c.extensionNamespaces << QStringLiteral("hl2");
    // No wideband converter view: that was the Hermes-Lite 2's EP4 bandscope,
    // which Protocol 2 does not carry (P2Transport answers it with a failure).
    c.widebandConverterView = std::nullopt;
    // No on-radio configuration store. The HL2 holds no state across a
    // connection beyond its registers — everything the operator can change
    // lives in this application, so there is nothing for a profile to name.
    c.hasProfiles = false;
    c.hasSelectableMicInputs = false;
    c.hasDownwardExpander = false;
    c.hasAgcThreshold = true; // Host receiver DSP implements threshold/off gain.

    // EMPTY: the HL2's receive filters are the host DSP's, and continuous.
    c.rxFilterWidthsHz = {};
    // The host modulator implements a continuous transmit passband.
    c.hasTxFilterControls = true;
    // No per-slice audio or per-pan IQ stream plane: the HL2 sends one raw IQ
    // feed and this host demodulates it.
    c.hasDaxStreams = false;
    // Every noise module for this radio runs on THIS host — the HL2 sends raw
    // IQ and has no firmware DSP to switch on. Gating the radio-side toggles
    // off is what stops them from looking operable; the client-side modules
    // (NR2/NR4/MNR/BNR/DFNR/RN2) are unaffected and remain available.
    c.hasRadioSideDsp = false;
    // Same reason, on the display plane: nothing in the HL2 computes a
    // waterfall black level, so the Black Level button's HW position would be
    // a mode that never produces one. Off <-> SW only. (#4606)
    c.hasRadioSideWaterfallAutoBlack = false;
    // No command plane to carry any of these. The HL2 has no text buffer for a
    // CW keyer, no voice recorder and no full-duplex setting — so the three
    // status-bar toggles that drive them go away rather than sitting greyed
    // out. The host-side equivalents are untouched: this radio still transmits
    // CW, and this client's own noise modules are the only DSP it has. TNF is
    // deliberately NOT gated — see the note in RadioCapabilities.h.
    // ANAN fork build 608: the program's own text keyer stands in for the
    // radio's (sendCwText) -- CWX window, F1-F12 macros (kept here, in
    // AppSettings), TCI cw_msg / cw_macros. No character progress from it.
    c.hasRadioSideCwKeyer = true;
    c.cwTextKeyerName = QStringLiteral("CWX");
    c.cwTextMinWpm = 5;
    c.cwTextMaxWpm = 60;
    c.cwTextHasProgress = false;
    c.cwTextHasStoredMacros = true;
    c.cwTextSupportsLive = true;
    c.cwTextSupportsSpeedModifiers = true;
    c.hasVoiceKeyer = false;
    c.hasFullDuplex = false;
    c.hasWaveforms = false;             // no installable plugin surface
    c.hasMultiClientSessions = false;   // one client owns the radio
    // Spots live in this client or nowhere. The Flex path publishes every
    // DX-cluster, RBN, WSJT-X, POTA and manual spot as `spot add` wire text and
    // waits for the radio's `spot <id>` status to put it on the panadapter. The
    // HL2 has no command plane, so RadioModel::sendCmd drops that text and no
    // status ever comes back: with this false, spots were fetched and never
    // drawn. True routes them into the passive-local SpotModel, the same
    // fallback Icom declares for the same reason.
    c.alwaysUseClientSideSpots = true;
    // Manual notches, and the one piece of DSP on this radio that is NOT absent
    // just because hasRadioSideDsp is false. The notch runs in WDSP on this
    // host, which is the whole point: the HL2 sends raw IQ, so a notch either
    // happens here or nowhere (oracle addendum 3 §B4).
    //
    // The ceiling is WDSP's own notch database size (RXA.c creates it with room
    // for 1024), not a guess. Each active notch inside the passband adds a
    // sub-band to the multi-bandpass mask, so the practical limit is taste
    // rather than capacity.
    // ANAN-100D port: 0 -- no manual notches (operator, 30.10: creating one
    // hung control of the radio; the +TNF button is removed). This also keeps
    // the panadapter's own "add notch" paths closed, so the WDSP notch code
    // below is unreachable.
    // ANAN fork build 1238 (operator, 01.01: "bring this back and make it
    // work"): sixteen. The hang of 30.10 was, by the journal, the build 527
    // pattern -- every tune step and notch drag a queued filter design under
    // the setup lock -- now coalesced in Hl2RxDsp (kNotchApplyMs).
    c.maxNotchFilters = 16;
    // A WDSP notched bandpass is a full null. There is no depth parameter to
    // map three Flex depths onto, so the depth submenu is hidden rather than
    // offering three settings that behave identically.
    c.notchHasDepth = false;
    // Set by the RX filter length and enforced silently — see Hl2RxDsp's
    // kMinNotchWidthHz. Reported so the UI's width choices match what the
    // operator will actually hear.
    c.notchMinWidthHz = Hl2RxDsp::kMinNotchWidthHz;
    c.notchMaxWidthHz = 6000.0;
    c.hasGpsLocation = false;           // no GNSS receiver on the board
    c.hasGpsSatelliteTelemetry = false;
    c.hasGpsFrequencyReference = false;
    c.hasGpsTimeConfiguration = false;
    c.hasGpsHardware = false;
    c.gpsHardwareRequiresPresence = false;
    // ANAN-100D port: Protocol 2 reports the supply rail (status bytes 49-50,
    // meter "+13.8A") and no PA temperature, so Radio Vitals shows volts and
    // hides the temperature gauge, which would otherwise sit empty.
    // Build 725: by model -- the Hermes-Lite 2 reports a PA temperature and
    // current and no supply rail.
    c.hasSupplyVoltageTelemetry = in.traits.hasSupplyVolts;
    c.hasPaTemperatureTelemetry = in.traits.hasPaTemp;
    c.hasPaCurrentTelemetry = in.traits.hasAmps;
    // PROC runs in this host's ClientComp (hostModulates), not in the radio.
    c.speechProcessorControl = std::nullopt;
    c.voxControl = std::nullopt;
    c.txMonitorControl = std::nullopt;
    c.lineoutControl = std::nullopt;
    // No register holds "Show TX in Waterfall" and nothing echoes it: the
    // client is the only memory the flag has.
    c.txWaterfallClientFlag = RadioCapabilities::TxWaterfallClientFlag{
        /*clientPersistsFlag*/ true};
    c.hasMainFanTelemetry = false;
    // The HL2 persists NOTHING across power cycles — "the radio reports no
    // VFO, so the app is authoritative and must push" (pushInitialState).
    // These are the domains the client owns as the radio's memory
    // (RFC #4603): consumed by RadioStateMemory, wired per-domain in the
    // RFC's PR 3 (per-band drive/LNA maps per nigelfenton's review).
    c.clientSettingsDomains = RadioCapabilities::ClientSettingsDomain::Tuning
                            | RadioCapabilities::ClientSettingsDomain::Passband
                            | RadioCapabilities::ClientSettingsDomain::SpanRate
                            | RadioCapabilities::ClientSettingsDomain::RfGain
                            | RadioCapabilities::ClientSettingsDomain::TxSetpoints
                            // The AGC runs in WDSP on THIS HOST — there is no
                            // AGC register in the HPSDR map to read back, so
                            // the client is the only place the operator's mode
                            // and threshold can live. Without this the channel
                            // reopened on Config's defaults every launch and
                            // the setting reverted to med/65 (#4909).
                            | RadioCapabilities::ClientSettingsDomain::Agc
                            // CW timing and sidetone are also host-owned. A
                            // Flex persists these in radio firmware; HL2 has no
                            // corresponding readable state, so RadioModel keeps
                            // the complete CW surface per radio.
                            | RadioCapabilities::ClientSettingsDomain::Cw
                            // Memories: the client owns them (persistsMemories
                            // is false above). NOTE the bank itself engages on
                            // persistsMemories and keeps its own SHARED
                            // document — this declaration is descriptive
                            // completeness, and Memories stays out of
                            // RadioStateMemory's ext gate (one domain, one
                            // document — RFC #4603 PR 6).
                            | RadioCapabilities::ClientSettingsDomain::Memories
                            // Receiver B.. and every receiver's own setpoints,
                            // and the notches: WDSP on this host holds them all.
                            | RadioCapabilities::ClientSettingsDomain::Receivers
                            | RadioCapabilities::ClientSettingsDomain::Notches;
    // (extensionNamespaces is declared above, with the freqcal/nb verbs it
    // names — an earlier revision of this comment claimed none existed.)
    return c;
}

void Hl2Backend::connectRadio(const RadioConnectRequest& request)
{
    // MicronSDR branch, build 921: a Micron-TRX on USB (AnanDiscovery lists it
    // with the serial "MICRON-<FTDI serial>"). The transport runs it in its
    // Micron mode; the session is one receiver at 48 kHz.
    {
        const bool micron = request.serial.startsWith(QLatin1String("MICRON-"));
        m_micron.store(micron, std::memory_order_relaxed);
        static_cast<micron::MicronTransport*>(m_metis)->setMicronMode(micron);
        anan::AnanUiState::instance().micronFullSpan = micron;   // build 929: no edge crop
        anan::AnanUiState::instance().wfNoiseStrip = true;       // build 992: every row has its strip
        anan::AnanUiState::instance().micronScopeHz =                // build 932
            micron ? micron::MicronUsb::bs0SpanHz(3) : 0;
        // Build 925: the band scope starts at 384 kHz (MicronSDR), its view
        // logic from scratch.
        m_micronScopeRate = 3;
        m_micronScopeSentHz = 0;
        m_micronScopeSentRate = -1;
        m_micronRx0SentHz = 0;
        m_micronAcc.clear();
        m_micronAccN = 0;
        m_micronAccSpanHz = 0.0;
        m_micronSm = MicronFrame();
        m_micronSmPreOver = MicronFrame();   // build 1043
        m_micronOverEndMs = 0;
        m_micronSmOver = MicronFrame();      // build 1044
        for (MicronFrame& c : m_micronCache)
            c = MicronFrame();
        m_micronNoiseDb = -200.0f;
        if (micron)
            qCInfo(lcHl2) << "Micron-TRX: connecting over USB, serial" << request.serial;
    }
    const QHostAddress host(request.host);
    // Build 194: a radio the discovery sweep found with Protocol 1 firmware
    // (its rates stop at 384 ksps; the transport picks the protocol itself).
    m_ananP1.store(anan::isProtocol1Host(host.toIPv4Address()), std::memory_order_relaxed);
    // Build 267: a forcedly assigned radio type, before the connect-time
    // discovery and the session's first packet.
    pushAnanForcedBoard();
    if (host.isNull()) {
        emit connectionError(QStringLiteral("ANAN: invalid host '%1'").arg(request.host));
        return;
    }

    // Point the stream-free poller at this radio now, before the stream exists.
    // Not for the connected case -- the cadence rule polls at zero while EP6 is
    // healthy -- but so the poller ALREADY knows the address when the stream
    // later stalls. Discovering the target at the moment of failure would mean
    // the one path meant to survive a broken stream depends on the machinery
    // that just broke.
    // MicronSDR branch: no network poll for a USB device.
    setTelemetryPollTarget(m_micron.load(std::memory_order_relaxed) ? QHostAddress() : host,
                           /*heldByOther=*/false);

    // A connect while the previous chains are still opening cannot be served
    // inline (buildReceivers() would destroy chains being opened, and
    // publishIoDsps() would block on the busy I/O thread). Supersede the build
    // and re-drive from finishDspSetup().
    if (m_pendingConnect) {
        qCInfo(lcHl2) << "HL2: connect requested while the DSP was still opening"
                      << "— queued behind it";
        ++m_connectGeneration;
        invalidateTxDspConfiguration();
        m_queuedConnect = std::make_unique<RadioConnectRequest>(request);
        return;
    }

    // A new connect re-derives the passband from the mode; a mid-session linkUp
    // (EP6 silence then resume) does not. See m_passbandDerivedThisConnect.
    m_passbandDerivedThisConnect = false;

    // Load this radio's frequency calibration first, before any frequency is
    // computed. Keyed by MAC (one crystal per radio); an empty serial gets the
    // family-wide row, empty by default, i.e. uncalibrated.
    m_radioSerial = request.serial;
    m_freqCalPpb = Hl2FreqCal::loadPpb(
        RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial));
    m_freqCalScale = Hl2FreqCal::scaleForPpb(m_freqCalPpb);
    if (m_freqCalPpb != 0)
        qCInfo(lcHl2) << "HL2: frequency calibration" << m_freqCalPpb << "ppb"
                      << "— effective clock"
                      << Hl2FreqCal::effectiveClockHz(m_freqCalPpb, Hl2FreqCal::kAnanClockHz) << "Hz";

    // WHICH HL2 THIS IS, from the same per-radio scope and for a related
    // reason: the calibration describes one crystal, and this describes one
    // BOARD. Loaded here, before mp is filled in below, because three of these
    // fields are start() parameters — the dither bit rides the config register
    // the very first frame carries, and the codec decides whether that frame's
    // audio slot may hold anything at all.
    m_hw = Hl2HardwareOptions::load(
        RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial));
    // ANAN-100D port: Protocol 2 has no CL1 reference input and no gateware
    // ATU request. A value left from the former HL2 Hardware page (where these
    // could be ticked) would zero the frequency calibration and refuse its
    // edits, with no control left to clear it.
    m_hw.cl1RefClock = false;
    m_hw.atuGateware = false;
    // AND RECONCILE THE TWO DOCUMENTS BEFORE ANYTHING IS COMPUTED FROM THEM.
    // The calibration and the hardware options are separate rows, loaded by the
    // two independent calls above and written by two independent operations, so
    // "CL1 on with a manual ppb standing" is a state that can exist on disk —
    // an interruption between the two writes leaves exactly it. Nothing later in
    // connectRadio() would notice: mp is filled from m_hw a few lines down and
    // the initial NCO and DSP frequencies are computed from m_freqCalScale, so
    // the session would come up correcting a disciplined clock by the error of
    // the crystal it no longer runs on, with the UI's ppb control disabled and
    // therefore unable to show or repair it (#5923 review).
    normalizeCl1Calibration("restored settings disagree");

    // The codec's resampler carries state across blocks; a new radio is a new
    // stream and must not be interpolated out of the last one's final sample.
    m_codecHavePrev = false;
    m_codecFwdResetSeq.fetch_add(1, std::memory_order_relaxed);
    if (m_hw != Hl2HardwareOptions{})
        qCInfo(lcHl2) << "HL2 hardware options: codec=" << static_cast<int>(m_hw.codec)
                      << "dither=" << m_hw.ditherBitOnWire()
                      << "random=" << m_hw.randomBit
                      << "filterBoard=" << static_cast<int>(m_hw.filterBoard)
                      << "n2adrHpf=" << m_hw.n2adrHpf
                      << "cl1=" << m_hw.cl1RefClock
                      << "atuGateware=" << m_hw.atuGateware;

    // RadioModel::onDisconnected() clears its notches, so none may survive here
    // unannounced: they would be nulls with no marker. The remembered ones come
    // back through replayRestoredSession(), which reports each with a new id.
    // m_nextNotchId deliberately keeps counting: an id is never reused.
    m_notches.clear();
    m_notchesEnabled = true;
    m_sessionReplayPending = true;

    // The span the operator last chose, snapped to a rate we can actually run
    // and to the current low-bandwidth ceiling. Applied BEFORE the explicit
    // param below so an automation/test caller can still pin a rate outright.
    //
    // Restoring this is what lets the default stay at the cheap 48 kHz: the
    // operator picks a wide span once and keeps it, instead of re-zooming every
    // launch, and nobody who never asked for it pays 25 Mbps.
    if (const double remembered = Hl2Settings::spanMhz(); remembered > 0.0)
        m_sampleRateHz = nearestIqRateHz(remembered * 1.0e6);

    // RFC #4603 PR 3: this radio's remembered state (validated in
    // applyRestoredState) seeds the session. Ordering is deliberate — the
    // legacy family-wide span above is the fallback, the per-radio restored
    // rate beats it, and the explicit automation/test params below beat both.
    if (m_haveRestoredState && m_restoredState.sampleRateHz > 0)
        m_sampleRateHz = m_restoredState.sampleRateHz;

    // Optional overrides from the namespaced params.
    if (request.params.contains(QStringLiteral("sampleRateHz")))
        m_sampleRateHz = request.params.value(QStringLiteral("sampleRateHz")).toInt();
    // MicronSDR branch, build 921: RX0 is 48 kHz whatever was remembered
    // (the restored state is validated before the connect knows the device).
    if (m_micron.load(std::memory_order_relaxed))
        m_sampleRateHz = 48000;
    if (request.params.contains(QStringLiteral("lnaGainDb")))
        m_lnaGainDb = request.params.value(QStringLiteral("lnaGainDb")).toInt();
    // m_dbRef is synced to the final m_lnaGainDb unconditionally at the seed
    // below (right before the wire command), so it cannot drift regardless of
    // which override params were supplied.
    // The frequency this session comes up on. Held locally until the receivers
    // exist, because m_rx is not built yet — how many of them there are is
    // decided a few lines below and depends on the sample rate settled above.
    double startFreqHz = 10'000'000.0;
    if (m_haveRestoredState && m_restoredState.rfFrequencyHz > 0.0)
        startFreqHz = m_restoredState.rfFrequencyHz;
    if (request.params.contains(QStringLiteral("rxFrequencyHz")))
        startFreqHz = request.params.value(QStringLiteral("rxFrequencyHz")).toDouble();

    // Per-band memory (RFC #4603 PR 3): the session comes up with the start
    // band's remembered LNA. The explicit param still wins via the guard.
    m_currentBandKey = hl2::bandKeyForHz(startFreqHz);
    {
        const bool paramPresent =
            request.params.contains(QStringLiteral("lnaGainDb"));
        const bool hasStored = m_lnaDbByBand.contains(m_currentBandKey);
        const AetherSDR::hl2::ConnectLna seed = AetherSDR::hl2::connectLna(
            m_haveRestoredState, hasStored,
            m_lnaDbByBand.value(m_currentBandKey, gainDefaultDb()),
            paramPresent,
            request.params.value(QStringLiteral("lnaGainDb")).toInt(),
            gainDefaultDb(), gainMinDb(), gainMaxDb());
        // Only take the live value when the policy actually had something to
        // say: with no restored state and no param it returns the default,
        // which must not stamp on a value the lines above already settled.
        if (m_haveRestoredState || paramPresent) {
            m_lnaGainDb = seed.liveDb;
        }
        m_lnaSessionPin = seed.sessionPin;
        if (m_lnaSessionPin) {
            qCInfo(lcHl2) << "HL2: lnaGainDb param pins" << m_lnaGainDb
                          << "dB for this session;" << m_currentBandKey
                          << "keeps its stored"
                          << m_lnaDbByBand.value(m_currentBandKey) << "dB";
        }
    }
    // Seed the DRIVE from the start band's memory and echo it upward NOW —
    // before linkUp — so TransmitModel carries the restored value when its
    // connect-time push fires (PR #4619 bench, nigelfenton: the push arrived
    // as apparent operator intent at the model default of 100 and overwrote
    // the stored per-band drive on every reconnect; Ozy311 traced the same
    // seam). With the model seeded, that push becomes a value-identical echo
    // — which setTxPower() now recognizes and declines to record.
    // Build 451: drive and TUNE power by the start receiver's mode group.
    m_currentPowerKey = powerGroupKey(m_haveRestoredState && !m_restoredState.mode.isEmpty()
                                          ? m_restoredState.mode
                                          : QStringLiteral("USB"));
    if (m_haveRestoredState) {
        const int drive =
            m_driveByBand.value(m_currentPowerKey, m_driveDefaultPercent);
        if (drive >= 0) {
            m_rfPowerPercent = drive;
            TransmitDelta delta;
            delta.rfPower = drive;
            emit transmitChanged(delta);
        }
        applyTuneMemoryFor(m_currentPowerKey);
    }

    // Receiver count: the smallest of what the operator asked for, what the
    // board has (discovery byte 0x13: hl2b5up_main reports 4, skimmer variants
    // 9-12 with no TX), and what the link carries at this rate (4 RX at 384
    // kHz is ~89 Mbit/s and drops packets). Connect always starts with one;
    // more come from "Add Panadapter" or replayRestoredSession() after link-up.
    // `numRx` is only an explicit connect param, for automation.
    m_requestedNumRx = 1;
    if (request.params.contains(QStringLiteral("numRx")))
        m_requestedNumRx = request.params.value(QStringLiteral("numRx")).toInt();
    if (m_requestedNumRx < 1)
        m_requestedNumRx = 1;

    const int rateLimited = ananReceiversAtRate(m_sampleRateHz, m_requestedNumRx);
    if (rateLimited < m_requestedNumRx) {
        qCInfo(lcHl2) << "HL2: link budget at" << m_sampleRateHz
                      << "Hz allows" << rateLimited << "receiver(s), not"
                      << m_requestedNumRx
                      << QString::asprintf("(%.1f Mbit/s)",
                             ep6BitsPerSecond(m_sampleRateHz, m_requestedNumRx) / 1e6);
    }
    // The board's own limit is applied by MetisClient::effectiveNumRx(), which
    // is the only place that has seen the discovery reply. We ask for what the
    // budget allows and read back what was actually configured.

    MetisClient::Params mp;
    mp.host = host;
    mp.port = request.port ? request.port : kMetisPort;
    if (request.localBindAddress.protocol() == QAbstractSocket::IPv4Protocol)
        mp.localAddress = request.localBindAddress;
    mp.sampleRate = sampleRateEnum(m_sampleRateHz);
    // The connect handshake IS the first commit: this rate goes into
    // MetisClient's initial command bank, so from here the radio is running at
    // it. Without seeding it here the first zoom of a session would capture the
    // 48 kHz construction default as its previousRate and a failed build would
    // "restore" a rate the operator never had.
    m_rateLedger.commit(m_sampleRateHz);
    // COMMANDED, not true-RF: this seeds MetisClient's initial RX and TX
    // command banks, which are register contents. Everything else in this
    // function keeps startFreqHz in the true-RF domain.
    mp.rxFrequencyHz = ncoCommandHz(startFreqHz);
    // EFFECTIVE. resetPersistedState() zeroes the automatic offset, so on the
    // ordinary connect path this equals the baseline; taking it through the
    // split anyway means no future caller can leave a connect seeding the
    // register with a number the rest of the session does not agree with.
    mp.lnaGainDb = lnaEffectiveDb();
    mp.numRx = rateLimited;
    m_boardMaxRx = request.params.value(QStringLiteral("boardMaxRx")).toInt();
    if (m_micron.load(std::memory_order_relaxed))
        m_boardMaxRx = 1;   // MicronSDR branch, build 921: RX0 only
    if (m_boardMaxRx <= 0) {
        // ASK THE RADIO. Connecting by IP skips the broadcast sweep, so nothing
        // has read discovery byte 0x13 and the board's receiver count is
        // unknown — which left the ceiling at whatever the register can encode
        // (7) on a board that has 4. Sending a count the gateware does not have
        // makes it stream slots with no DDC behind them: correctly framed,
        // correctly paced, all-zero IQ on the receivers that do not exist.
        //
        // A UNICAST discovery to the host we are about to connect to answers it
        // in one round trip, using the same parser the broadcast sweep uses.
        // Short timeout: this is on the connect path, and a board that does not
        // answer just leaves us with the conservative default below.
        QMetaObject::invokeMethod(m_metis, [this, &host, &mp] {
            for (const auto& d : m_metis->discover(400, host, kMetisPort)) {
                // Keep the interface even when an older/short discovery reply
                // omits byte 20; it is still the route that reached the radio.
                if (mp.localAddress.isNull())
                    mp.localAddress = d.localAddress;
                m_ananBoardId = d.reply.boardId;
                resolveAnanModel();
                if (d.reply.numRx > 0) {
                    m_boardMaxRx = d.reply.numRx;
                    break;
                }
            }
        }, Qt::BlockingQueuedConnection);
    }
    if (m_boardMaxRx <= 0) {
        // Still unknown — a short reply, or a radio that did not answer the
        // unicast probe. Assume the SHIPPING gateware's four (hl2b5up_main is
        // built with NR=4) rather than the register's maximum. Guessing high
        // hands out receivers that stream zeros and look like a dead antenna;
        // guessing low costs at most a receiver the operator can still not have.
        m_boardMaxRx = kAssumedBoardMaxRx;
        qCInfo(lcHl2) << "HL2: board did not report a receiver count — assuming"
                      << m_boardMaxRx << "(shipping gateware NR)";
    } else {
        qCInfo(lcHl2) << "HL2: board reports" << m_boardMaxRx << "receiver(s)";
    }
    mp.boardMaxRx = m_boardMaxRx;
    // ANAN-100D port: the model's mic connector / ADC2 options, in place
    // before the session sends its first Transmitter Specific packet.
    resolveAnanModel();
    pushAnanModelOptions();
    // Build 726: a Hermes-Lite 2's settings, before mp takes the codec, the
    // dither (speaker / PWM) bit and CL1 from m_hw below.
    if (ananIsHl2())
        pushHl2Options();
    // The filter board must be right from the first config frame: the radio
    // reports no state. All receivers start on one frequency, so this is that
    // frequency's filter (see applyBandFilter()). The receive byte, since some
    // boards have the low-pass in the TX path only (Hl2HardwareOptions::
    // FilterBoard).
    mp.ocFilterByte = m_hw.ocReceiveByteForHz(startFreqHz);
    m_ocFilterByte = static_cast<int>(mp.ocFilterByte);
    // The variant fields that are start() parameters. The dither bit and the
    // codec must be right on the FIRST frame for the same reason the filter
    // byte must: nothing reads them back, so a value applied one frame later is
    // a frame of the wrong thing — a SquareSDR 2's speaker clicking on at
    // connect, or a sample written into a bare HL2's EADDR.
    mp.ditherBit   = m_hw.ditherBitOnWire();
    mp.randomBit   = m_hw.randomBit;
    mp.hasCodec    = m_hw.hasLocalCodec();
    mp.cl1RefClock = m_hw.cl1RefClock;
    // Identity for the CL1 latch, which is per-radio while MetisClient is not.
    mp.radioSerial = m_radioSerial;
    qCInfo(lcHl2).nospace()
        << "HL2 band filter: " << QString::asprintf("0x%02X", m_ocFilterByte)
        << " (" << ocFilterName(mp.ocFilterByte) << ") for "
        << QString::number(startFreqHz / 1.0e6, 'f', 6) << " MHz, trigger=connect";
    // Seed the reference from the gain we are about to command, so the very
    // first spectrum frame is already on the same footing as every later one.
    m_dbRef.setLnaGainDb(lnaEffectiveDb());

    // Build the receivers before start(): opening a WDSP channel runs on the
    // I/O thread (~19 s on a first-ever open generating FFTW wisdom, 40-175 ms
    // after; docs/HERMES.md §10, §22.3), which would stall EP2 and the
    // gateware watchdog would halt the stream. The count comes from the static
    // effectiveNumRx(mp), the same clamp the client applies: EP6 carries no
    // receiver count, so host and radio must agree.
    const int actualNumRx = MetisClient::effectiveNumRx(mp);
    mp.numRx = actualNumRx;

    buildReceivers(actualNumRx);
    for (Receiver& r : m_rx) {
        r.sliceFreqHz = startFreqHz;
        r.ncoHz = startFreqHz;
    }

    // Seed the remembered AGC (#4909); the only place receivers are seeded
    // (see seedReceiverAgc()). The state is settled here and pushed to the DSP
    // later by beginDspSetup()/pushInitialState(). Seeded for a different
    // radio (keyed on serial), or when receivers have no carried state (after
    // tearDownReceivers()). Not on a same-radio reconnect whose receivers kept
    // their live per-receiver AGC.
    if (request.serial != m_agcSeededSerial || !m_rxCarriedState) {
        m_agcSeededSerial = request.serial;
        seedReceiverAgc();
        seedOpenReceiversFromMemory();
        if (!m_rx.empty()) {
            mp.rxFrequencyHz = ncoCommandHz(m_rx.front().ncoHz);
        }
    }

    Hl2RxDsp::Config dc;
    dc.inputSampleRateHz = m_sampleRateHz;
    dc.fftSize = spectrumFftSizeFor(0.0, m_sampleRateHz);   // build 230
    dc.audioSampleRateHz = 24000;   // AudioEngine's native RX rate

    // The transmit chain follows the TX RECEIVER's mode, not "the mode": with
    // several receivers there is no single one. Built here, on the GUI thread,
    // where m_rx may be read; the open itself happens with the others.
    const Receiver* txRx = rx(m_txDdc);
    const QString txMode = txRx ? txRx->mode : QStringLiteral("USB");
    Hl2TxDsp::Config tc;
    tc.inputSampleRateHz = 24000;    // AudioEngine's rate; submitTxAudio re-checks
    // The ANAN's DUC I&Q runs at 192 kHz (Protocol 2), so WDSP's TXA
    // produces the DUC rate directly (no resampler in the wire).
    tc.outputSampleRateHz = anan::kDucSampleRateHz;
    // ANAN-100D port (operator, 31.10: "SSB starts with a noticeable delay"):
    // 128-sample blocks (5.3 ms) instead of 512 (21 ms) -- the TX chain's
    // buffering is per block, and P2Transport primes on one output block.
    tc.dspBlockSize = 128;
    tc.mode = modeFromString(txMode);
    // Sideband-correct from the first key, not from the first mode change. The
    // struct default is a positive 300..2700, so connecting straight into LSB
    // or DIGL would otherwise transmit on the upper sideband until the operator
    // happened to change mode.
    {
        const auto [txLo, txHi] = effectiveTxPassband(txMode);
        tc.filterLowHz  = txLo;
        tc.filterHighHz = txHi;
    }
    // Build 1109: connected straight into RTTY -- the RTTY keyer's waveform
    // from the first key (pushTxPassband keeps this on every later change).
    {
        const bool rtty = txMode.compare(QLatin1String("RTTY"), Qt::CaseInsensitive) == 0;
        m_rttyTxIo.store(rtty, std::memory_order_relaxed);
        RttyTx::instance().setArmed(rtty);
    }
    // Remember the target the modulator is being handed, so the health snapshot
    // and the unkey diagnostic both report what it is RUNNING rather than what
    // a default-constructed Config would have said. Assigned from `tc` and not
    // from the default so it stays correct the day this Config sets the field.
    m_alcTargetPeak = tc.alcTargetPeak;
    // ANAN-100D port (operator, 31.10: "the limiter will not let the level
    // reach full scale; shouting shows real power only while ALC is red").
    // Measured on the operator's own recording through the real chain: the
    // HL2's pre-modulator peak ALC (instant attack, 500 ms release) pulls a
    // whole syllable down after each peak -- loudest 100 ms -9.6 dBFS; without
    // it -6.8 dBFS, the peak still at -0.1 dBFS. WDSP's own TXA ALC (always on,
    // 1 ms attack, 10 ms decay, max gain 1, after the TX filter) limits the
    // RF envelope exactly as in Thetis, so the HL2 stage is off here; its hard
    // clamp at full scale stays as the backstop.
    tc.alcEnabled = false;

    // Echo the passband the modulator is configured with, so the Phone applet
    // shows a restored value. Emitted now rather than after the async open:
    // the value is decided, and this still precedes linkUp.
    {
        TransmitDelta delta;
        delta.txFilterLow = tc.filterLowHz;
        delta.txFilterHigh = tc.filterHighHz;
        emit transmitChanged(delta);
    }

    // Hand the opens to the I/O thread and RETURN. finishDspSetup() picks the
    // connect back up from here, on this thread, once they are done.
    m_pendingConnect = std::make_unique<PendingConnect>();
    m_pendingConnect->mp = mp;
    m_pendingConnect->dc = dc;
    m_pendingConnect->tc = tc;
    m_pendingConnect->actualNumRx = actualNumRx;
    m_pendingConnect->generation = ++m_connectGeneration;
    beginDspSetup();
}

void Hl2Backend::beginDspSetup()
{
    if (!m_pendingConnect)
        return;

    const int actualNumRx = m_pendingConnect->actualNumRx;
    // The TX chain counts as a setup step only in the TXA build, which opens a
    // WDSP transmit channel (the costliest cold-cache step). The phasing build
    // only designs two FIR kernels.
    const int total = actualNumRx + (AETHER_HL2_TX_TXA ? 1 : 0);

    // The chains to open, snapshotted on THIS thread. m_rx is GUI-thread-only
    // (see its declaration), so the I/O thread gets a plain vector of the
    // pointers it may touch and never the container they came out of.
    std::vector<Hl2RxDsp*> chains;
    chains.reserve(static_cast<std::size_t>(actualNumRx));
    std::vector<Hl2RxDsp::Config> configs;
    configs.reserve(static_cast<std::size_t>(actualNumRx));
    for (int i = 0; i < actualNumRx; ++i) {
        Receiver& r = m_rx[static_cast<std::size_t>(i)];
        Hl2RxDsp::Config dc = m_pendingConnect->dc;
        dc.fftSize = spectrumFftSizeFor(r.zoomViewHz, dc.inputSampleRateHz);   // build 230
        dc.mode = modeFromString(r.mode);
        // Passband through dspFilterHz(), which folds in the CW BFO (#4914).
        std::tie(dc.filterLowHz, dc.filterHighHz) = dspFilterHz(r);
        // The AGC pair, same as the other two Config assembly sites
        // (createPanadapter and the zoom rebuild). Without it every channel
        // opened on Config's defaults and stayed there until pushInitialState()
        // ran at linkUp, so a restored AGC did not reach the DSP for the first
        // second of audio — found as "the first second has the wrong AGC"
        // rather than as a restore bug, which is why the three sites should
        // look identical.
        dc.agcMode = wdspAgcMode(r.agcMode);
        dc.maximumAgcGainDb = agcCeilingFor(r);
        chains.push_back(r.dsp);
        configs.push_back(dc);
    }

    emit dspSetupProgress(tr("Preparing the receive chain…"), 0, total);
    // MIRRORED TO THE LOG, because dspSetupProgress has exactly one consumer in
    // the tree and it is MainWindow — so the phase is visible to an operator
    // watching a dialog and invisible to everyone else, which is why a headless
    // run showed nothing between here and the wire. (#5413.)
    qCInfo(lcHl2) << "HL2 DSP setup: opening" << total << "receive chain(s)";
    m_pendingConnect->clock.start();
    armDspSetupWatchdog();

    const Hl2TxDsp::Config tc = m_pendingConnect->tc;
    Hl2TxDsp* txDsp = m_txDsp;
    // QPointer guards a backend destroyed mid-build. The cross-thread reads
    // are sound because ~Hl2Backend() blocks on the I/O thread, so this lambda
    // always finishes first; QPointer is not thread-safe, so non-blocking
    // teardown would need another mechanism (docs/HERMES.md §22.4).
    QPointer<Hl2Backend> self(this);

    QMetaObject::invokeMethod(chains.empty() ? static_cast<QObject*>(txDsp)
                                             : static_cast<QObject*>(chains.front()),
        [self, chains, configs, tc, txDsp, total] {
        // ---- I/O THREAD ----
        //
        // Serial rather than parallel on purpose, and it is not about ordering:
        // FFTW's planner is not thread-safe, and Hl2Spectrum builds a plan in
        // its constructor. Two of these at once corrupt the planner's state.
        DspSetupResult result;
        result.rxOk.resize(chains.size(), false);
        result.rxChannelId.resize(chains.size(), -1);
        result.rxErr.resize(chains.size());
        for (std::size_t i = 0; i < chains.size(); ++i) {
            if (self) {
                const int done = static_cast<int>(i);
                // PURE STAGE TEXT — no counter. The label renders the fraction
                // from done/total (MainWindow::wireBackendSeam), so numbering
                // here too put two fractions over two denominators on screen:
                // "Preparing receiver 1 of 2… (1 of 3)".
                const QString stage = tr("Preparing the receive chain…");
                QMetaObject::invokeMethod(self, [self, stage, done, total] {
                    if (self)
                        emit self->dspSetupProgress(stage, done, total);
                }, Qt::QueuedConnection);
            }
            std::string err;
            result.rxOk[i] = chains[i]->configure(configs[i], &err);
            result.rxErr[i] = err;
            if (result.rxOk[i])
                result.rxChannelId[i] = chains[i]->wdspChannelId();
            else
                break;   // the GUI thread trims from here; opening past it is waste
        }
        // Announced only in the build where it is a real step -- see `total`
        // above. In the phasing build this stays silent, because announcing a
        // step that is over before the label repaints is worse than saying
        // nothing.
        if (AETHER_HL2_TX_TXA && self) {
            const QString stage = tr("Preparing the transmit chain…");
            const int done = static_cast<int>(chains.size());
            QMetaObject::invokeMethod(self, [self, stage, done, total] {
                if (self)
                    emit self->dspSetupProgress(stage, done, total);
            }, Qt::QueuedConnection);
        }
        if (txDsp) {
            // ANAN-100D port (01.11): the modulator lives on the transmit
            // thread -- configured there (this thread waits, as before when
            // it ran inline here; the planner lock serialises FFTW).
            if (QThread::currentThread() == txDsp->thread()) {
                result.txOk = txDsp->configure(tc, &result.txErr);
            } else {
                QMetaObject::invokeMethod(txDsp, [txDsp, &tc, &result] {
                    result.txOk = txDsp->configure(tc, &result.txErr);
                }, Qt::BlockingQueuedConnection);
            }
        }

        // ---- back to the GUI thread ----
        QMetaObject::invokeMethod(self, [self, result] {
            if (self)
                self->finishDspSetup(result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void Hl2Backend::armDspSetupWatchdog()
{
    if (!m_dspSetupWatchdog) {
        m_dspSetupWatchdog = new QTimer(this);
        m_dspSetupWatchdog->setSingleShot(true);
        connect(m_dspSetupWatchdog, &QTimer::timeout, this,
                &Hl2Backend::onDspSetupWatchdog);
    }
    m_dspSetupWatchdog->start(
        static_cast<int>(AetherSDR::hl2::dspSetupNextCheckMs(0)));
}

void Hl2Backend::onDspSetupWatchdog()
{
    if (!m_pendingConnect) {
        return;               // finished between the fire and this slot
    }
    const qint64 elapsed = m_pendingConnect->clock.elapsed();
    switch (AetherSDR::hl2::dspSetupAction(elapsed)) {
    case AetherSDR::hl2::DspSetupAction::None:
        // Fired early (a timer can). Look again at the point that matters.
        m_dspSetupWatchdog->start(
            static_cast<int>(AetherSDR::hl2::dspSetupNextCheckMs(elapsed)));
        return;
    case AetherSDR::hl2::DspSetupAction::Warn:
        // NOT a failure. A machine's first WDSP open measures its FFT plans
        // rather than loading them and is legitimately slow (#5052) — 98 s on a
        // quiet machine, 188 s under load — so this says so and keeps waiting;
        // the alternative is failing a connect that is working. It repeats,
        // because the wait it is reporting can be minutes long.
        qCWarning(lcHl2) << "HL2 DSP setup: still opening after" << elapsed
                         << "ms — a first open on this machine can be slow;"
                         << "will fail at"
                         << AetherSDR::hl2::kDspSetupFailMs / 1000 << "s";
        m_dspSetupWatchdog->start(
            static_cast<int>(AetherSDR::hl2::dspSetupNextCheckMs(elapsed)));
        return;
    case AetherSDR::hl2::DspSetupAction::Fail:
        break;
    }

    qCWarning(lcHl2) << "HL2 DSP setup: gave up after" << elapsed << "ms";

    // Invalidate, do not tear down: the I/O thread may be inside configure()
    // on these chains. Bump the generation and leave m_pendingConnect set, so
    // finishDspSetup()'s stale branch releases the chains (else WDSP's 32-slot
    // pool leaks) and connectRadio() keeps queuing behind the build (#5415).
    ++m_connectGeneration;
    // Before the emits, not after: a connectionError handler can re-enter this
    // object, and the stale branch must see this flag whatever it does.
    m_pendingConnect->finishSignalled = true;
    invalidateTxDspConfiguration();
    emit connectionError(
        tr("%1: the DSP setup did not finish within %2 seconds")
            .arg(radioDisplayName())
            .arg(AetherSDR::hl2::kDspSetupFailMs / 1000));
    // So a caller waiting on the phase is released rather than left hanging on
    // a signal that now never comes. The build is still running; the flag above
    // keeps the stale branch from emitting this a second time.
    emit dspSetupFinished();
}

// ANAN fork build 762 (operator, 26.11: "add the diagnostics"): one line a
// minute per receiver while connected -- the spectrum frames its DSP chain
// published, those that reached the backend (and go on to the panadapter),
// the partial windows a packet gap discarded, and the gaps let through
// (Hl2RxDsp::onSequenceGap). Counts are for the last minute. "DSP 0" with
// gaps counted = packet loss starving the FFT; DSP > 0 but "to pan 0" = the
// frames stop in the backend; both normal and the screen empty = drawing.
void Hl2Backend::spectrumDiagTick()
{
    if (!m_connected)
        return;
    for (const auto& ids : m_ids.all()) {
        const int ui = ids.uiNumber;
        if (ui < 0 || ui >= 4)
            continue;
        const Receiver* r = rx(ids.ddcIndex);
        if (!r || !r->dsp)
            continue;
        const std::size_t u = static_cast<std::size_t>(ui);
        const std::array<quint64, 4> now{r->dsp->spectrumFramesOut(), m_specAccepted[u],
                                         r->dsp->spectrumGapDiscards(),
                                         r->dsp->spectrumGapsTolerated()};
        std::array<quint64, 4>& last = m_specDiagLast[u];
        auto d = [&](int k) {
            return now[static_cast<std::size_t>(k)] >= last[static_cast<std::size_t>(k)]
                       ? now[static_cast<std::size_t>(k)] - last[static_cast<std::size_t>(k)]
                       : now[static_cast<std::size_t>(k)];
        };
        qCInfo(lcHl2).nospace() << "ANAN spectrum diag RX" << ui + 1 << " (last minute): DSP frames "
                                << d(0) << ", to the panadapter " << d(1)
                                << ", windows discarded at packet gaps " << d(2)
                                << ", packet gaps let through " << d(3);
        last = now;
    }
}

void Hl2Backend::finishDspSetup(const DspSetupResult& result)
{
    // Stopped on EVERY exit below, including the two early returns — a timer
    // left running past the phase it measures would fail a connect that had
    // already succeeded.
    if (m_dspSetupWatchdog) {
        m_dspSetupWatchdog->stop();
    }
    if (!m_pendingConnect) {
        return;
    }
    qCInfo(lcHl2) << "HL2 DSP setup: chains open after"
                  << m_pendingConnect->clock.elapsed() << "ms";
    // A disconnect, or a second connect, arrived while the chains were opening.
    // The wire was never started, so there is nothing to stop — but the chains
    // ARE open, and leaving them open would leak WDSP channels out of the
    // 32-slot pool on every abandoned connect.
    if (m_pendingConnect->generation != m_connectGeneration) {
        qCInfo(lcHl2) << "HL2: connect superseded while the DSP was opening —"
                      << "releasing the chains it built";
        // Read before the reset: the phase watchdog may already have ended the
        // phase for a caller that could not wait for this moment.
        const bool alreadyFinished = m_pendingConnect->finishSignalled;
        m_pendingConnect.reset();
        // Safe to block inside here: the build has finished, so the I/O thread
        // is back at its event loop and publishIoDsps() returns promptly.
        tearDownReceivers();
        if (!alreadyFinished) {
            emit dspSetupFinished();
        }
        // A connect that arrived mid-build has been waiting for exactly this.
        if (m_queuedConnect) {
            const RadioConnectRequest queued = *m_queuedConnect;
            m_queuedConnect.reset();
            connectRadio(queued);
        }
        return;
    }

    MetisClient::Params mp = m_pendingConnect->mp;
    const int actualNumRx = m_pendingConnect->actualNumRx;
    m_pendingConnect.reset();

    // m_rx STILL HOLDS actualNumRx RECEIVERS. Worth stating, because the loop
    // below indexes it with a count snapshotted in beginDspSetup() and the two
    // phases no longer run back to back — event-loop turns pass between them.
    // Nothing can resize it in that window: the only two paths that do are
    // createPanadapter() and removePanadapter(), and both return early unless
    // m_connected, which is set from linkUp — that is, only after the wire this
    // function has not started yet. A connect or a disconnect landing here is
    // the generation counter's job and is handled above.
    for (int i = 0; i < actualNumRx; ++i) {
        const bool dspOk = result.rxOk[static_cast<std::size_t>(i)];
        const std::string& err = result.rxErr[static_cast<std::size_t>(i)];
        if (!dspOk) {
            // Receiver 0 failing is a failed connect. A LATER receiver failing
            // is not: the radio works, there is simply one fewer panadapter, and
            // refusing the whole session over it would be a worse outcome than
            // the degradation. Trim to what opened and carry on.
            if (i == 0) {
                invalidateTxDspConfiguration();
                // Withdraw every receiver's meter: buildReceivers() declared one
                // per receiver, none will ever report, and a refused connect
                // emits no disconnected() for RadioModel to wipe the catalogue.
                // The chains are left for the next buildReceivers(). Looked up
                // through the map (the ddc<->ui identity is not an invariant;
                // see Hl2Receivers.h); ui 0's meter is a no-op here.
                for (int k = 0; k < actualNumRx; ++k) {
                    if (const Hl2ReceiverIds* gone = m_ids.byDdc(k)) {
                        withdrawSliceLevelMeter(gone->uiNumber);
                    }
                }
                emit connectionError(
                    QStringLiteral("DSP: %1").arg(QString::fromStdString(err)));
                emit dspSetupFinished();
                return;
            }
            qCWarning(lcHl2) << "HL2: receiver" << i << "DSP failed —"
                             << QString::fromStdString(err)
                             << "; running" << i << "receiver(s)";
            // Withdraw, then destroy, as in removePanadapter() and
            // releaseReceiverDsps(): the chains are already published to the
            // sample path, and deleteLater() lets the I/O thread close their
            // WDSP channel and FFTW plan. Meters are withdrawn for receivers
            // i..actualNumRx-1 (receiver i opened and declared one), before
            // m_ids.truncate(i), by UI number from the map.
            for (int k = i; k < actualNumRx; ++k) {
                if (const Hl2ReceiverIds* gone = m_ids.byDdc(k)) {
                    withdrawSliceLevelMeter(gone->uiNumber);
                }
            }
            std::vector<Hl2RxDsp*> doomed;
            for (int k = i; k < actualNumRx; ++k) {
                if (Hl2RxDsp* d = m_rx[static_cast<std::size_t>(k)].dsp) {
                    doomed.push_back(d);
                    m_rx[static_cast<std::size_t>(k)].dsp = nullptr;
                }
            }
            m_rx.resize(static_cast<std::size_t>(i));
            publishIoDsps();
            for (Hl2RxDsp* d : doomed) {
                d->disconnect(this);
                d->deleteLater();
            }
            // The wire must carry the TRIMMED count. Leaving mp.numRx at the
            // requested value made the radio send slots nothing was listening
            // on, and made blocks.size() disagree with the fan-out list.
            mp.numRx = i;
            // truncate(), NOT reset(i): the receivers that DID open have their
            // dspChannel and analyzerId recorded already, and reset() would put
            // them back to -1 — losing exactly the ids that cannot be re-derived
            // from the index.
            m_ids.truncate(i);
            break;
        }
        // The WDSP channel id is knowable only after the open, and it is
        // whatever the shared 32-slot pool had free. Carrying it back from the
        // I/O thread rather than deriving it from i is the entire point of the
        // index-space map.
        if (auto* ids = m_ids.mutableByDdc(i)) {
            ids->dspChannel = result.rxChannelId[static_cast<std::size_t>(i)];
            ids->analyzerId = i;   // Hl2Spectrum is per-receiver and owned by it
        }
    }
    if (!result.txOk)
        qWarning() << "Hl2Backend: TX DSP unavailable —"
                   << QString::fromStdString(result.txErr) << "(receive is unaffected)";

    // ---- and only now, the wire ----
    //
    // Every DSP chain is open and configured, so from the first EP6 packet there
    // is somewhere for the samples to go, and the I/O thread is free to pace EP2
    // without a multi-second WDSP open standing in front of it. See the ordering
    // note above buildReceivers().
    //
    // Blocking: start() constructs the QUdpSocket, which must take the I/O
    // thread's affinity, and we need to know whether the bind succeeded.
    bool started = false;
    QMetaObject::invokeMethod(m_metis, [this, &mp, &started] {
        started = m_metis->start(mp);
    }, Qt::BlockingQueuedConnection);
    if (!started) {
        tearDownReceivers();   // do not leave WDSP channels open on a failed connect
        // MicronSDR branch, build 921: the USB open's own reason.
        if (m_micron.load(std::memory_order_relaxed)) {
            QString why;
            QMetaObject::invokeMethod(m_metis, [this, &why] {
                why = static_cast<micron::MicronTransport*>(m_metis)->lastError();
            }, Qt::BlockingQueuedConnection);
            emit connectionError(QStringLiteral("Micron-TRX: %1").arg(why));
            emit dspSetupFinished();
            return;
        }
        emit connectionError(QStringLiteral("ANAN: could not open the UDP socket"));
        emit dspSetupFinished();
        return;
    }

    // Assert a known TX drive rather than inheriting whatever the board held.
    // ZERO is deliberate: this backend has no drive-level control wired to the
    // UI yet, so anything higher would be an un-commanded power level chosen by
    // a default. An operator raising it explicitly is the only way it should go up.
    setTxDriveLevel(0);
    emit dspSetupFinished();

    // Initial slice/pan state is published from the linkUp handler above, once
    // connected() has fired and RadioModel has finished staging the old session.
}

void Hl2Backend::invalidateTxDspConfiguration()
{
    if (!m_txDsp) {
        return;
    }
    QThread* const txThread = m_txThread ? m_txThread : m_ioThread;
    if (!txThread || !txThread->isRunning()
        || QThread::currentThread() == m_txDsp->thread()) {
        m_txDsp->invalidateConfiguration();
        return;
    }
    // Serializes after an in-flight configure and before any later read-back.
    // Never wait here: a cancelled cold WDSP open can still take minutes.
    QMetaObject::invokeMethod(m_txDsp, [dsp = m_txDsp] {
        dsp->invalidateConfiguration();
    }, Qt::QueuedConnection);
}

void Hl2Backend::disconnectRadio()
{
    // Build 1072: the PA protection's hold ends with the session.
    m_paProtActive = false;
    m_paProtGoodSinceMs = 0;
    paProtectResetWindow();   // build 1124
    if (anan::AnanUiState::instance().paProtActive.exchange(false, std::memory_order_relaxed))
        anan::AnanUiState::instance().paProtSerial.fetch_add(1, std::memory_order_relaxed);   // build 1127
    m_paProtBandKey.clear();   // build 1125
    anan::AnanUiState::instance().wfNoiseStrip = false;   // build 992
    // ANAN fork build 1032 (log 21:53, 1031: after "stop" the null RX output
    // came back -- the radio speaker still "wanted" AetherRX -- and 15 s
    // later the liveness watchdog restarted RX on the REAL card, held in
    // exclusive mode with no radio, every 15 s). The radio's speaker goes
    // with the session; the next connect sets it again (ananPushCodecMix).
    anan::AnanCodecFeed::instance().setWanted(false);
    m_splits = {};   // build 470: the SPLIT VFOs end with the session
    retirePcmStreams();
    if (m_audioMixer) {   // build 373: the audio thread's stream ends with it
        pushAudioMix();
        QMetaObject::invokeMethod(m_audioMixer, "stopStream", Qt::QueuedConnection);
    }
    invalidateTxDspConfiguration();
    // Invalidate any DSP build still in flight. Without this, a disconnect
    // during the opens would be followed by finishDspSetup() starting a wire
    // for a session the operator has already left. The build itself cannot be
    // cancelled — WDSP's OpenChannel does not return early — so it runs to
    // completion on the I/O thread and finishDspSetup() releases what it built.
    ++m_connectGeneration;
    // The phase watchdog goes with it: the operator has left, so a later fire
    // would report a failure for a connect nobody is waiting on.
    if (m_dspSetupWatchdog) {
        m_dspSetupWatchdog->stop();
    }
    // The stream-free poller keeps its target across a disconnect ON PURPOSE.
    // The operator is most likely to want the radio's temperature and PTT state
    // in the moments after a session ends badly, and that is exactly when the
    // in-band path has nothing. The cadence rule decides whether it actually
    // polls: NotConnected polls only while something is reading the health
    // snapshot, so a disconnect the operator walks away from goes quiet on its
    // own within kHealthDemandWindowMs.

    // And a connect PARKED BEHIND that build is stale for the same reason: the
    // operator has since asked to be disconnected. Leaving it here made
    // finishDspSetup()'s supersede branch re-drive it — a second full build
    // ending in MetisClient::start(), for a session nobody is in. Measured:
    // connect, connect, disconnect gave two dspSetupFinished and a running wire.
    m_queuedConnect.reset();
    cancelTxTail();

    if (m_metis)
        // Queued: serialises behind whatever the I/O thread is doing.
        QMetaObject::invokeMethod(m_metis, "stop");   // linkDown -> disconnected()
}

bool Hl2Backend::isConnected() const
{
    return m_connected;
}

QString Hl2Backend::sliceMeterName(int uiNumber)
{
    // The first receiver keeps the bare "SLC:LEVEL" the single-receiver backend
    // published, so every existing consumer (MeterModel bindings, the automation
    // bridge, the health dialog) keeps working untouched. Only the receivers
    // that did not exist before get a suffix.
    return uiNumber == 0 ? QStringLiteral("SLC:LEVEL")
                         : QStringLiteral("SLC%1:LEVEL").arg(uiNumber);
}

int Hl2Backend::sliceLevelMeterIndex(int uiNumber)
{
    return uiNumber == 0 ? 1 : kSliceLevelMeterBase + uiNumber;
}

void Hl2Backend::defineSliceLevelMeter(int uiNumber)
{
    // Receiver 0's is defineMeters()' business — see the header. Declaring it
    // here as well would allocate a SECOND "SLC"/"LEVEL" definition for slice 0
    // and MeterModel's per-slice cache keeps the last one, so the bare
    // "SLC:LEVEL" updates would start resolving to whichever index won.
    if (uiNumber <= 0) {
        return;
    }
    MeterDef d;
    d.index = sliceLevelMeterIndex(uiNumber);
    d.source = QStringLiteral("SLC");
    // THE FIELD THAT WAS MISSING. The suffix in sliceMeterName() is a transport
    // detail; this is the identity. MeterModel::defineMeter keys its per-slice
    // cache on source == "SLC" exactly, so a definition calling itself "SLC1"
    // would be accepted, appear in allMeters(), and still never key the cache —
    // it would look fixed and change nothing.
    d.sourceIndex = uiNumber;
    d.name = QStringLiteral("LEVEL");
    d.unit = QStringLiteral("dBm");
    d.low = -140.0;
    d.high = 0.0;
    d.description = QStringLiteral("Receive signal level, receiver %1").arg(uiNumber + 1);
    emit meterDefined(d);
}

void Hl2Backend::withdrawSliceLevelMeter(int uiNumber)
{
    if (uiNumber <= 0) {
        return;
    }
    // MeterModel::removeMeter purges m_sLevelIdxBySlice for this index, so a
    // closed receiver stops appearing in the meter list instead of freezing at
    // its last reading.
    emit meterRemoved(sliceLevelMeterIndex(uiNumber));
}

void Hl2Backend::setSliceFrequency(int sliceId, double hz)
{
    if (SplitVfo* sp = splitByUi(sliceId)) {
        // Build 470: the SPLIT VFO -- its own frequency, nothing else moves
        // (the owner's NCO stays; out of its window the VFO is not heard).
        if (!(hz > 0.0))
            return;
        sp->freqHz = hz;
        pushSplitShift(sliceId - kSplitUiBase);
        if (sp->tx)
            setTxFrequency(hz);
        emitSplitSliceState(sliceId - kSplitUiBase);
        return;
    }
    ananUnkeyEvent(QStringLiteral("setSliceFrequency %1 Hz").arg(hz, 0, 'f', 0));
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;   // a slice that is not running: see ddcForSlice
    r->sliceFreqHz = hz;

    // Keep the NCO — and therefore the panadapter centre — where it is, and put
    // the slice at an offset inside the passband. Only when the target would
    // fall outside the usable window does the NCO move, and then it re-centres
    // on the target.
    //
    // Before this the slice frequency WAS the NCO, so the pan centre tracked
    // every tune and the whole display slid under the cursor on each click.
    // That also made a slice offset from centre unrepresentable, which is what
    // a Flex-shaped UI assumes it can do.
    const double halfSpanHz = panRateHz() / 2.0;
    // Stay clear of the band edges: the passband rolls off there, and a slice
    // parked in the roll-off would be attenuated for no visible reason.
    const double usableHz = halfSpanHz * kUsablePassbandFraction;
    // The window is judged on where the receiver LISTENS (dial + its RIT), so
    // a RIT offset past the edge moves the NCO too.
    const double tunedHz = rxTunedHz(*r);
    const bool ritApplies = (tunedHz != r->sliceFreqHz);
    // ANAN fork build 653 (operator, 23.11: "zoom 3x, Center Lock, I drag the
    // panadapter -- after about a screen the whole panadapter is recalculated,
    // though plenty of bins are drawn beyond the screen"). OUR ERROR, since
    // build 372: a Center Lock drag step tuned the receiver first, against
    // the window of the clean 80 % (0.4 of the rate from the NCO), while the
    // drag lets the view -- and the receiver in its middle -- go to
    // kDragReach (0.48 of the rate less half the view). Zoomed in, the drag
    // reach comes close to the window (at 3x: 65 against 77 kHz at 192 kHz)
    // or passes it (deeper zoom), so a quick step took the receiver out of
    // the window and it recentred the NCO on itself and DROPPED THE AVERAGE:
    // a fresh panadapter, and no "pan move" line in the log. The step now
    // moves the view first (setPanCenter, the shifted average) and the
    // receiver after it, judged against the whole captured band; the
    // release brings the view back inside the clean 80 % (settlePanViews).
    // ANAN fork build 655 (operator, 23.11: "in zoom the bounce off the
    // screen does not work and the filter goes off screen -- I told you to
    // bounce off the SCREEN, not off the edge of the panadapter"). Build 651
    // bounced only at full span, where the screen and the receiver's window
    // are one. Zoomed in, the screen is the view: a receiver tuned a little
    // past the view's edge (a knob / wheel / key step, not a jump), without
    // RIT, moves the VIEW so the receiver sits at kEdgeBounceFraction of the
    // half view from its centre, on the side of that edge -- the view moves
    // inside the captured band as a drag does (setPanCenter, the NCO only
    // with its lead and the average shifted), and the receiver is then judged
    // against the whole captured band so it does not recentre the NCO and
    // drop the average; the settle timer brings the view back inside the
    // clean 90 %.
    // Build 656: the bounce fires a little BEFORE the screen's edge -- when
    // the filter's outer edge passes kEdgeBounceTrigger of the half screen
    // (a step, not a jump: at most a quarter of the half screen past it), at
    // full span as well as zoomed. Zoomed: the view moves (as above). Full
    // span: the NCO bounces in the branch below (edgeSide).
    bool viewBounced = false;
    int edgeSide = 0;   // +1: the filter reached the right edge, -1: the left
    double edgeHalfViewHz = 0.0;
    double edgeLandHz = 0.0;   // build 844: where the view / NCO centre lands
    if (!r->ctunOff && !m_lockDragStep && !ritApplies) {
        const double rateHz = panRateHz();
        const bool zoomed = r->zoomViewHz > 0.0 && r->zoomViewHz < rateHz * anan::usableSpanFraction();
        const double viewCenterHz = panCenterHz(*r);
        const double halfViewHz = panViewHz(*r) / 2.0;
        const double triggerHz = halfViewHz * kEdgeBounceTrigger;
        const double filterHiHz = std::max(r->filterLowHz, r->filterHighHz);
        const double filterLoHz = std::min(r->filterLowHz, r->filterHighHz);
        // ANAN fork build 844 (operator, 27.11): View > Appearance >
        // Panadapter. "Jump From The Display" (as before): the trigger is the
        // screen's edge (the filter's outer edge past kEdgeBounceTrigger of
        // the half screen). "Jump From The End": the end of the band the
        // radio processes -- the receiver's clean window (NCO +- the usable
        // half span); zoomed in, the view stays put until then, the receiver
        // off the screen or not. Any tune now (the operator: "any tuning"),
        // no longer steps only. "Jump From Edge": the receiver lands 0 % (the
        // filter's outer edge held at the trigger: the panadapter just moves
        // along), 25 % (a quarter of the screen in from that edge) or 50 %
        // (the middle) -- build 651's 70 % of the half screen (15 % in) is
        // gone.
        auto& st = AppSettings::instance();
        const bool fromEnd = st.value(QStringLiteral("PanJumpFromEnd"), QStringLiteral("False"))
                                 .toString() == QLatin1String("True");
        int jumpPct = st.value(QStringLiteral("PanJumpFromEdgePct"), 25).toInt();
        if (jumpPct != 0 && jumpPct != 25 && jumpPct != 50)
            jumpPct = 25;
        if (halfViewHz > 0.0) {
            if (fromEnd) {
                const double rightNcoOffHz = tunedHz + filterHiHz - r->ncoHz;
                const double leftNcoOffHz = tunedHz + filterLoHz - r->ncoHz;
                if (rightNcoOffHz > usableHz)
                    edgeSide = 1;
                else if (leftNcoOffHz < -usableHz)
                    edgeSide = -1;
            } else {
                const double rightOffHz = tunedHz + filterHiHz - viewCenterHz;
                const double leftOffHz = tunedHz + filterLoHz - viewCenterHz;
                if (rightOffHz > triggerHz)
                    edgeSide = 1;
                else if (leftOffHz < -triggerHz)
                    edgeSide = -1;
            }
        }
        if (edgeSide != 0) {
            // ANAN fork build 954 (operator, 1.12: "a very large zoom, the
            // filter takes much of the screen; tuned so that its edge OPPOSITE
            // the dial comes to the window's edge, the program crashes").
            // OUR ERROR, of build 844: the 25 % / 50 % landing placed the DIAL
            // there, so a filter wide against the view still stuck out past
            // the edge after the jump; setPanCenter's drag bounce then retuned
            // the receiver, whose tune jumped the view again, and so on --
            // the two called each other until the stack ran out. (The same
            // landing let the filter leave the panadapter on LSB with MIDI
            // tuning.) Now the FILTER lands: its middle 25 % of the screen in
            // from that edge, or in the middle; at 0 % its outer edge stays
            // at the trigger. Either way the whole filter is kept inside the
            // triggers where it fits (filterFitCenterHz); one wider than that
            // is centred. And the view move no longer bounces the receiver
            // (m_sliceEdgeBounce).
            const double fLoHz = tunedHz + filterLoHz;
            const double fHiHz = tunedHz + filterHiHz;
            double wantHz = 0.0;
            if (jumpPct == 0) {
                // The filter's outer edge stays at the trigger of the screen.
                const double outerHz = edgeSide > 0 ? fHiHz : fLoHz;
                wantHz = outerHz - edgeSide * triggerHz;
            } else {
                wantHz = (fLoHz + fHiHz) / 2.0
                         - edgeSide * halfViewHz * (1.0 - 2.0 * jumpPct / 100.0);
            }
            edgeLandHz = std::round(filterFitCenterHz(wantHz, fLoHz, fHiHz, triggerHz));
        }
        edgeHalfViewHz = halfViewHz;
        (void)edgeHalfViewHz;   // build 844: the landing is edgeLandHz now
        if (zoomed && edgeSide != 0) {
            if (const auto* ids = m_ids.byDdc(ddc)) {
                // Build 954: this view move does not bounce the receiver back.
                const bool wasEdgeBounce = m_sliceEdgeBounce;
                m_sliceEdgeBounce = true;
                setPanCenter(ids->panId, edgeLandHz, PanCenterIntent::Drag);
                m_sliceEdgeBounce = wasEdgeBounce;
                viewBounced = true;
            }
            edgeSide = 0;
        }
    }
    const double windowHz = (m_lockDragStep || viewBounced)
        ? std::max(usableHz, halfSpanHz * 0.96) : usableHz;
    const bool outsideWindow = std::abs(tunedHz - r->ncoHz) > windowHz;
    // A move RIT alone caused is undone when RIT stops applying to this
    // receiver (cleared or zeroed) — the NCO comes back
    // to the dial, or the pan centre stays offset by the old RIT for good.
    const bool ritReturn = !outsideWindow && !ritApplies && r->ncoMovedForRit;
    if (r->ctunOff) {
        // Build 326: CTUN OFF -- the hardware NCO follows the tune so the
        // passband sits in the middle of the view; one register write, the
        // view on the NCO, a fresh average. No window, no lead, no settle.
        const double target = ctunNcoHz(*r);
        if (target != r->ncoHz) {
            moveNcoForView(ddc, *r, target, target);
            dropPanAverage(*r);
        }
        r->ncoMovedForRit = false;
        r->viewOffsetHz = 0.0;
        r->viewForNcoHz = r->ncoHz;
    } else if (outsideWindow || ritReturn || edgeSide != 0) {
        // Judged against the NCO BEFORE it moves: did the dial alone fit?
        r->ncoMovedForRit = outsideWindow && ritApplies
            && std::abs(r->sliceFreqHz - r->ncoHz) <= usableHz;
        // ANAN fork build 651: a receiver tuned a little past the window's
        // edge (a step of a knob / wheel / keys, not a jump elsewhere), at
        // full span, without RIT: the receiver bounces back to
        // kEdgeBounceFraction of the half window from the centre, on the same
        // side (build 652), instead of the middle. Anything else is centred
        // on the receiver as before.
        double newNcoHz = tunedHz;
        {
            const double offHz = tunedHz - r->ncoHz;
            const bool fullView = !(r->zoomViewHz > 0.0
                && r->zoomViewHz < panRateHz() * anan::usableSpanFraction());
            if (edgeSide != 0)   // build 656 / 844: the landing of the jump
                newNcoHz = edgeLandHz;
            else if (outsideWindow && !ritApplies && fullView
                && std::abs(offHz) - usableHz <= halfSpanHz * 0.25)
                newNcoHz = std::round(tunedHz - (offHz > 0.0 ? 1.0 : -1.0) * usableHz * kEdgeBounceFraction);
        }
        r->ncoHz = newNcoHz;
        if (m_metis)
            // THIS receiver's NCO register, not RX1's. The two-argument overload
            // is the whole reason the receivers can sit on different bands.
            QMetaObject::invokeMethod(m_metis, "setRxFrequencyHz", Qt::QueuedConnection,
                Q_ARG(int, ddc),
                Q_ARG(std::uint32_t, ncoCommandHz(newNcoHz)));
        // Notch centres are measured from the NCO, so moving it without saying
        // so leaves every notch parked at its old RF frequency — the operator
        // tunes across the band and the notches follow them, which is precisely
        // the behaviour a TRACKING notch exists to avoid.
        pushNotchTune(*r);
        // The averaged panadapter is on the old axis too.
        dropPanAverage(*r);
    }

    // shift = slice - NCO: the wire places frequency F at -(F - NCO), so this
    // puts the slice at baseband (hl2_shift_test). rxShiftHz(), not
    // dspShiftHz(): in CW the detector's zero is a pitch away from the slice.
    if (r->dsp)
        QMetaObject::invokeMethod(r->dsp, "setShift", Qt::QueuedConnection,
            Q_ARG(double, rxShiftHz(*r)));

    // The TX NCO (addr 0x01) is a separate register that does not follow the
    // RX DDC; unset, it keeps its last value (zero after boot). It follows the
    // transmit-owning receiver only, not the last tuned slice. Sent even when
    // TX is disabled: it keys nothing.
    if (ddc == m_txDdc) {
        setTxFrequency(r->sliceFreqHz);
        // Per-band memory follows the TRANSMIT-owning receiver (RFC #4603
        // PR 3): leaving a band records its LNA/drive, entering one applies
        // what it remembered. Keyed to the TX slice because drive and LNA are
        // radio-wide hardware — a second receiver browsing another band must
        // not drag the transmitter's setpoints around.
        applyPerBandStateFor(r->sliceFreqHz, "tune");
    }

    // The companion filter board is band hardware in the ANTENNA path, shared by
    // every receiver, and on transmit it is what keeps the harmonics legal.
    // Change-gated inside, so tuning within a band sends nothing.
    applyBandFilter("tune");
    // Tuning one receiver can take the set on or off a shared band, which is
    // what the WIDE indicator reports.
    publishWideState();

    emitSliceState(ddc);
    emitPanState(ddc);
    notifyOperatingStateChanged();
}

// Upstream ran DIGU/DIGL with AGC off (#5629: medium AGC raises the noise
// between FT8 frames for a decoder fed with audio). Build 549: they run the
// DIGI group's own AGC mode (digitalAgc: digiAgcMode(), or "off" for the FTX
// receiver). The other modes' AGC is held meanwhile and returns on leaving.
bool Hl2Backend::followModeAgc(Receiver& r, const QString& previousMode,
                               const QString& digitalAgc)
{
    const bool wasDigital = isDigitalDataMode(previousMode);
    const bool isDigital = isDigitalDataMode(r.mode);
    if (isDigital && !wasDigital) {
        r.agcModeBeforeDigital = r.agcMode;
        r.agcMode = digitalAgc;
        return true;
    }
    if (wasDigital && !isDigital && !r.agcModeBeforeDigital.isEmpty()) {
        r.agcMode = r.agcModeBeforeDigital;
        r.agcModeBeforeDigital.clear();
        return true;
    }
    return false;
}

void Hl2Backend::setSliceMode(int sliceId, const QString& requested)
{
    if (splitByUi(sliceId))
        sliceId -= kSplitUiBase;   // build 470: the SPLIT VFO is a clone of its owner
    ananUnkeyEvent(QStringLiteral("setSliceMode %1").arg(requested));
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;

    // Same gate as applyRestoredState(): aliases canonicalise so the combo can
    // show them (#5580), and a mode modeFromString() does not map is refused,
    // since it would demodulate as USB; the re-publish puts SliceModel's
    // optimistic mode back. Cannot weaken the key refusal: receiveOnlyModes
    // lists each alias pair both ways or neither (hl2_mode_vocabulary_test).
    if (!isKnownModeString(requested)) {
        qCWarning(lcHl2) << "HL2: refusing mode" << requested
                         << "- this radio demodulates only" << publishedModeStrings();
        emitSliceState(ddc);
        return;
    }
    const QString mode = canonicalOfferedMode(requested);

    const QString previous = r->mode;
    r->mode = mode;
    const WdspChannel::Mode wdsp = modeFromString(mode);

    // The passband follows the mode, since no radio-side DSP echoes one back.
    // Adopted only on a mode change, so an operator's filter edit survives
    // until the next mode change.
    // ANAN fork build 1004: the passband left behind is remembered for the
    // previous mode, and the one remembered for the new mode comes back (the
    // mode's default when none is).
    if (!previous.isEmpty() && previous.compare(mode, Qt::CaseInsensitive) != 0) {
        loadModeFilterMemory();
        QHash<QString, QPair<int, int>>& mem = m_modeFilterMem[ddc];
        mem.insert(previous.toUpper(), qMakePair(r->filterLowHz, r->filterHighHz));
        auto [lo, hi] = defaultPassbandForMode(mode);
        const auto it = mem.constFind(mode.toUpper());
        if (it != mem.cend()
            && restorablePassband(it->first, it->second, cwBfoOffsetHz(mode, m_cwPitchHz) != 0.0)) {
            lo = it->first;
            hi = it->second;
            qCInfo(lcHl2).noquote() << "HL2: receiver" << ddc << mode << "passband from memory"
                                    << lo << ".." << hi << "Hz";
        }
        r->filterLowHz  = lo;
        r->filterHighHz = hi;
        storeModeFilterMemory();
    }

    // Build 549: the DIGI group's AGC; off for the receiver FTX has taken.
    const int ftxSlice = ftx::FtxState::instance().sliceId;
    const bool ftxRx = isFtxDdc(ftxSlice >= 0 ? ddcForSlice(ftxSlice) : -1, ddc);
    if (followModeAgc(*r, previous, ftxRx ? QStringLiteral("off") : digiAgcMode()) && r->dsp) {
        QMetaObject::invokeMethod(r->dsp, "setAgc", Qt::QueuedConnection,
            Q_ARG(int, wdspAgcMode(r->agcMode)),
            Q_ARG(double, agcCeilingFor(*r)));
    }

    // Mode first, then passband, re-pushed on every mode set: in WDSP the NBP
    // filter edges select the sideband, and SetRXAMode/SetTXAMode rebuild that
    // stage, discarding any filter applied before them.
    if (r->dsp) {
        const auto [dspLo, dspHi] = dspFilterHz(*r);
        QMetaObject::invokeMethod(r->dsp, "setMode", Qt::QueuedConnection,
            Q_ARG(WdspChannel::Mode, wdsp));
        QMetaObject::invokeMethod(r->dsp, "setFilter", Qt::QueuedConnection,
            Q_ARG(double, dspLo), Q_ARG(double, dspHi));
        // The BFO is part of the mode, so entering or leaving CW moves the
        // shift as well as the passband. Without this the detector's zero would
        // still be sitting on the marker from the previous mode: CW would tune
        // a pitch low, and coming back OUT of CW would leave every other mode
        // tuned a pitch high, which reads as "the radio is off frequency" long
        // after the operator has left CW behind.
        QMetaObject::invokeMethod(r->dsp, "setShift", Qt::QueuedConnection,
            Q_ARG(double, rxShiftHz(*r)));
    }

    // The transmit sideband follows the slice. Without this, switching to LSB
    // would receive on the lower sideband and still transmit on the upper.
    //
    // The passband half of that was missing entirely: Hl2TxDsp::setFilter
    // existed and had no caller, so the TX chain ran on its construction-time
    // 300..2700 for every mode of the session. Same ordering rule as RX.
    //
    // Only the TX receiver's mode reaches the modulator: putting receiver 3 into
    // CW to listen for beacons must not switch the transmitter out of SSB.
    if (m_txDsp && ddc == m_txDdc) {
        QMetaObject::invokeMethod(m_txDsp, "setMode", Qt::QueuedConnection,
            Q_ARG(WdspChannel::Mode, wdsp));
        pushTxPassband(mode);
    }
    if (ddc == m_txDdc) {
        ananPushCwKeyer();   // keyer + host-IQ gate follow the mode at once
        applyPowerGroupFor(mode, "mode");   // build 451: drive / TUNE per mode group
        // Build 1125 (operator, 20.12): a new mode starts without the PA
        // protection's hold; a bad SWR takes it again within the first
        // second of RF.
        if (!previous.isEmpty() && previous.compare(mode, Qt::CaseInsensitive) != 0)
            paProtectRelease("transmit mode changed");
    }
    emitSliceState(ddc);
    ctunCenter(ddc);   // build 326: the passband moved with the mode
    notifyOperatingStateChanged();
}

void Hl2Backend::setSliceFilter(int sliceId, int lowHz, int highHz)
{
    if (splitByUi(sliceId))
        sliceId -= kSplitUiBase;   // build 470: the SPLIT VFO is a clone of its owner
    ananUnkeyEvent(QStringLiteral("setSliceFilter %1..%2").arg(lowHz).arg(highHz));
    applyReceiverFilter(ddcForSlice(sliceId), lowHz, highHz);
}

// Build 1004: setSliceFilter's body, also used by applyModeFilterMemory().
void Hl2Backend::applyReceiverFilter(int ddc, int lowHz, int highHz)
{
    Receiver* r = rx(ddc);
    if (!r)
        return;
    r->filterLowHz = lowHz;
    r->filterHighHz = highHz;
    if (r->dsp) {
        // The operator's cuts are carrier-relative; the demodulator's are not.
        // Pushing lowHz/highHz straight through would be correct for every mode
        // except CW and silently wrong there — a dragged filter edge would move
        // the passband a pitch away from where the operator dropped it.
        const auto [dspLo, dspHi] = dspFilterHz(*r);
        QMetaObject::invokeMethod(r->dsp, "setFilter", Qt::QueuedConnection,
            Q_ARG(double, dspLo), Q_ARG(double, dspHi));
    }
    emitSliceState(ddc);
    ctunCenter(ddc);   // build 326: keep the passband in the middle
    notifyOperatingStateChanged();
}

// ANAN fork build 1004: the per-mode passband memory (see the header).
void Hl2Backend::loadModeFilterMemory()
{
    if (m_modeFilterMemLoaded)
        return;
    m_modeFilterMemLoaded = true;
    m_modeFilterMem.clear();
    const QString text =
        AppSettings::instance().value(QStringLiteral("AnanRxModeFilters"), QString()).toString();
    const QJsonObject all = QJsonDocument::fromJson(text.toUtf8()).object();
    for (auto rit = all.constBegin(); rit != all.constEnd(); ++rit) {
        bool ok = false;
        const int ddc = rit.key().toInt(&ok);
        if (!ok || ddc < 0 || !rit.value().isObject())
            continue;
        const QJsonObject modes = rit.value().toObject();
        for (auto mit = modes.constBegin(); mit != modes.constEnd(); ++mit) {
            const QJsonArray pair = mit.value().toArray();
            if (pair.size() != 2)
                continue;
            m_modeFilterMem[ddc].insert(mit.key().toUpper(),
                                        qMakePair(pair.at(0).toInt(), pair.at(1).toInt()));
        }
    }
}

void Hl2Backend::storeModeFilterMemory()
{
    QJsonObject all;
    for (auto rit = m_modeFilterMem.constBegin(); rit != m_modeFilterMem.constEnd(); ++rit) {
        QJsonObject modes;
        for (auto mit = rit.value().constBegin(); mit != rit.value().constEnd(); ++mit)
            modes.insert(mit.key(), QJsonArray{mit.value().first, mit.value().second});
        if (!modes.isEmpty())
            all.insert(QString::number(rit.key()), modes);
    }
    AppSettings::instance().setValue(QStringLiteral("AnanRxModeFilters"),
        QString::fromUtf8(QJsonDocument(all).toJson(QJsonDocument::Compact)));
}

QJsonObject Hl2Backend::modeFilterMemory()
{
    loadModeFilterMemory();
    // The open receivers' current passbands are the memory of their modes.
    for (int ddc = 0; ddc < static_cast<int>(m_rx.size()); ++ddc) {
        const Receiver* r = rx(ddc);
        if (!r || !m_ids.byDdc(ddc) || r->mode.isEmpty())
            continue;
        m_modeFilterMem[ddc].insert(r->mode.toUpper(), qMakePair(r->filterLowHz, r->filterHighHz));
    }
    storeModeFilterMemory();
    return QJsonDocument::fromJson(
        AppSettings::instance().value(QStringLiteral("AnanRxModeFilters"), QString())
            .toString().toUtf8()).object();
}

void Hl2Backend::applyModeFilterMemory(const QJsonObject& memory)
{
    AppSettings::instance().setValue(QStringLiteral("AnanRxModeFilters"),
        QString::fromUtf8(QJsonDocument(memory).toJson(QJsonDocument::Compact)));
    m_modeFilterMemLoaded = false;
    loadModeFilterMemory();
    int applied = 0;
    for (int ddc = 0; ddc < static_cast<int>(m_rx.size()); ++ddc) {
        const Receiver* r = rx(ddc);
        if (!r || !m_ids.byDdc(ddc) || r->mode.isEmpty())
            continue;
        const auto mit = m_modeFilterMem.constFind(ddc);
        if (mit == m_modeFilterMem.cend())
            continue;
        const auto it = mit.value().constFind(r->mode.toUpper());
        if (it == mit.value().cend()
            || !restorablePassband(it->first, it->second, cwBfoOffsetHz(r->mode, m_cwPitchHz) != 0.0))
            continue;
        if (it->first == r->filterLowHz && it->second == r->filterHighHz)
            continue;
        applyReceiverFilter(ddc, it->first, it->second);
        ++applied;
    }
    qCInfo(lcHl2) << "HL2: per-mode passband memory replaced," << applied << "receiver(s) changed";
}

double Hl2Backend::ctunNcoHz(const Receiver& r) const noexcept
{
    return std::round(rxTunedHz(r) + (r.filterLowHz + r.filterHighHz) / 2.0);
}

void Hl2Backend::ctunCenter(int ddc)
{
    Receiver* r = rx(ddc);
    if (!r || !r->ctunOff)
        return;
    const double target = ctunNcoHz(*r);
    if (target == r->ncoHz && viewOffsetHz(*r) == 0.0)
        return;
    if (target != r->ncoHz) {
        moveNcoForView(ddc, *r, target, target);
        dropPanAverage(*r);
    }
    r->ncoMovedForRit = false;
    r->viewOffsetHz = 0.0;
    r->viewForNcoHz = r->ncoHz;
    if (r->dsp)
        QMetaObject::invokeMethod(r->dsp, "setShift", Qt::QueuedConnection,
            Q_ARG(double, rxShiftHz(*r)));
    applyBandFilter("tune");
    publishWideState();
    emitPanState(ddc);
}

void Hl2Backend::setSliceAgc(int sliceId, const QString& mode, int thresholdDb)
{
    if (SplitVfo* sp = splitByUi(sliceId)) {
        // Build 489: the threshold is the SPLIT VFO's own; the AGC mode
        // stays its receiver's (a clone), so a new mode goes to the receiver
        // with the receiver's threshold.
        const int owner = sliceId - kSplitUiBase;
        sp->agcThresholdDb = qBound(0, thresholdDb, 100);
        const Receiver* orx = rx(ddcForSlice(owner));
        if (orx && !mode.isEmpty() && mode.compare(orx->agcMode, Qt::CaseInsensitive) != 0)
            setSliceAgc(owner, mode, orx->agcThresholdDb);
        ananSubAgcStep(ddcForSlice(owner));
        emitSplitSliceState(owner);
        return;
    }
    ananUnkeyEvent(QStringLiteral("setSliceAgc %1 %2").arg(mode).arg(thresholdDb));
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    const QString m = mode.trimmed().toLower();

    // AGC threshold: the slice's 0..100 maps to 0..60 dB of WDSP max gain, so
    // the default 65 lands at 39 dB. Measured on WWV 10 MHz USB: clean through
    // 40 dB, clipping hard by 50 dB.
    // Validated on the way in so capture only stores what restore accepts; an
    // unknown mode string leaves the mode unchanged.
    if (!m.isEmpty() && isKnownAgcModeString(m)) {
        // A changed mode is the operator's choice, so leaving DIGU/DIGL no
        // longer overrides it. A threshold change repeats the current mode.
        if (m != r->agcMode) {
            // Build 549: in DIGU / DIGL the choice is the DIGI group's -- it
            // is stored for it, and the other modes' held AGC still returns
            // on leaving. The FTX receiver: as before.
            const int ftxSlice = ftx::FtxState::instance().sliceId;
            const bool ftxRx = isFtxDdc(ftxSlice >= 0 ? ddcForSlice(ftxSlice) : -1, ddc);
            if (isDigitalDataMode(r->mode) && !ftxRx)
                storeDigiAgcMode(m);
            else
                r->agcModeBeforeDigital.clear();
        }
        r->agcMode = m;
    } else if (!m.isEmpty()) {
        qCWarning(lcHl2) << "HL2: ignoring unknown AGC mode" << mode
                         << "- keeping" << r->agcMode;
    }
    r->agcThresholdDb = qBound(0, thresholdDb, 100);
    // THE REMEMBERED PAIR IS THE LAST ONE THE OPERATOR SET, on whichever
    // receiver. Capture used to read rx(m_txDdc) instead, which split the model:
    // a change on RX2 fired the notify, then the debounced capture rewrote the
    // document with RX1's unchanged pair, so the change that TRIGGERED the
    // capture was not the change that got captured — and the next launch seeded
    // every receiver from it. Flat restore is the deliberate design (see
    // seedReceiverAgc); this makes the capture side agree with it.
    // A data mode's own "off" is not the operator's choice and is not captured.
    m_agcMode = r->agcModeBeforeDigital.isEmpty() ? r->agcMode
                                                  : r->agcModeBeforeDigital;
    m_agcThresholdDb = r->agcThresholdDb;
    // WDSP IS TOLD WHAT THE RECEIVER NOW HOLDS, not what the caller asked for.
    // Deriving from `m` meant a refused mode still reached the DSP as
    // wdspAgcMode()'s medium fallback while r->agcMode, the applet echo and the
    // persisted document all kept the old value — the same four-way
    // disagreement the check above exists to end, with the DSP as the one
    // surface nobody can see. It also fixes the empty-mode call (a
    // threshold-only change), which used to send medium over whatever mode the
    // receiver was actually running.
    const double ceilingDb = agcCeilingFor(*r);
    if (r->dsp)
        QMetaObject::invokeMethod(r->dsp, "setAgc", Qt::QueuedConnection,
            Q_ARG(int, wdspAgcMode(r->agcMode)), Q_ARG(double, ceilingDb));
    emitSliceState(ddc);
    // The capture half. setSliceMode/setSliceFilter next door have always said
    // this and AGC never did, so the operator's AGC was the one control on this
    // radio that moved, took effect, and was gone by the next launch (#4909).
    notifyOperatingStateChanged();
}

void Hl2Backend::setSliceNoiseBlanker(int sliceId, AetherSDR::NoiseBlankerKind kind,
                                      int level, AetherSDR::NoiseBlankerFill fill)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    // PER-RECEIVER, unlike the notches. A notch is a fact about a frequency and
    // therefore about the radio; a blanker setting is a judgement about how
    // aggressively to gate one receiver's audio, and two receivers on different
    // bands can legitimately disagree. The slice model already holds it
    // per-slice, so honouring that is also what stops the second receiver's
    // toggle from moving the first one's.
    r->nbKind = kind;
    r->nbLevel = qBound(0, level, 100);
    r->nbFill = fill;
    pushNoiseBlanker(*r);
    notifyOperatingStateChanged();
}

// ANAN fork build 317: transverters, kept on the host (AnanXvtr.h). Each
// change is saved, reported back as the `xvtr N` status a Flex sends, and the
// registers and band filters re-pushed, so a receiver already on the band
// moves with it.
void Hl2Backend::publishTransverters()
{
    for (const anan::Xvtr& x : anan::AnanXvtrStore::instance().all())
        emit transverterStatus(x.index,
                               anan::AnanXvtrStore::statusKvs(x, m_tuningMinHz, m_tuningMaxHz));
}

ReceiveDispatch Hl2Backend::requestTransverter(const TransverterRequest& request,
                                               const RadioSetupCompletion& completion)
{
    using Field = TransverterRequest::Field;
    if (!request.valid())
        return ReceiveDispatch::Unsupported;
    auto& store = anan::AnanXvtrStore::instance();
    int idx = request.id;
    if (request.field == Field::Create) {
        idx = store.create();
    } else if (request.field == Field::Remove) {
        if (!store.find(idx))
            return ReceiveDispatch::Unsupported;
        store.remove(idx);
        QMap<QString, QString> gone;
        gone[QStringLiteral("in_use")] = QStringLiteral("0");
        emit transverterStatus(idx, gone);
    } else {
        anan::Xvtr* x = store.find(idx);
        if (!x)
            return ReceiveDispatch::Unsupported;
        switch (request.field) {
        case Field::Name: x->name = std::get<QString>(request.value).left(6); break;   // build 358: what the band button holds
        case Field::RfFrequencyMhz: x->rfMhz = std::get<double>(request.value); break;
        case Field::IfFrequencyMhz: x->ifMhz = std::get<double>(request.value); break;
        case Field::LoErrorMhz: x->loErrorMhz = std::get<double>(request.value); break;
        case Field::RxGainDb: x->rxGainDb = std::get<double>(request.value); break;
        // Build 357: on this radio the field is the power ceiling in percent.
        case Field::MaximumPowerDbm:
            x->maxDrivePct = std::clamp(std::get<double>(request.value), 0.0, 100.0);
            break;
        case Field::RxOnly: x->rxOnly = std::get<bool>(request.value); break;
        case Field::DisablePa: x->disablePa = std::get<bool>(request.value); break;   // build 637
        case Field::Create: case Field::Remove: case Field::Count: return ReceiveDispatch::Unsupported;
        }
        store.save();
    }
    if (const anan::Xvtr* x = store.find(idx))
        emit transverterStatus(idx, anan::AnanXvtrStore::statusKvs(*x, m_tuningMinHz, m_tuningMaxHz));
    qCInfo(lcHl2) << "ANAN transverter" << idx << "field" << static_cast<int>(request.field)
                  << "->" << store.all().size() << "configured";
    if (m_connected) {   // a receiver or TX already on that band follows
        repushAllFrequencies();
        if (const Receiver* t = rx(m_txDdc))
            setTxFrequency(t->sliceFreqHz);
        applyBandFilter("transverter");
    }
    if (completion)
        completion({RadioSetupReply::Kind::Accepted, 0, QString()});
    return ReceiveDispatch::Dispatched;
}

// ANAN fork build 1065 (operator, 14.12: "Radio Setup -> Filters -- see that
// everything there is connected and make it control, but for FreeDV and the
// rest leave it as it is"; the digital modes all stay as they are). Slider
// position 0..3 (Low Latency .. Sharp) -> 1024 / 2048 / 4096 / 8192 taps;
// Auto -> the fixed policy (Hl2RxDsp::rxFilterTapsFor: 2048, 4096 with a
// notch). Saved in the settings (AnanRxFilterVoiceLevel / ...Auto, the same
// for Cw); the Digital row is not offered (RadioSetupDialog).
namespace {
int ananFilterTapsForLevel(int level)
{
    static const int kTaps[4] = {1024, 2048, 4096, 8192};
    return kTaps[std::clamp(level, 0, 3)];
}
// Build 1069: the third row is the transmit voice filter (at the 192 kHz DSP
// rate: 5.3 / 10.7 / 21.3 / 42.7 ms linear-phase delay; the last is the fixed
// length, Hl2TxDsp::kTxFilterTaps).
int ananTxFilterTapsForLevel(int level)
{
    static const int kTaps[4] = {2048, 4096, 8192, 16384};
    return kTaps[std::clamp(level, 0, 3)];
}
} // namespace

void Hl2Backend::applyOperatorFilterTaps(const char* why)
{
    auto& s = AppSettings::instance();
    // Build 1071: no Auto any more (Default sets the slider); an Auto saved
    // by 1065..1070 is the default position, which runs what Auto ran.
    const bool voiceAuto = s.value(QStringLiteral("AnanRxFilterVoiceAuto"), QStringLiteral("True"))
                               .toString() == QLatin1String("True");
    const bool cwAuto = s.value(QStringLiteral("AnanRxFilterCwAuto"), QStringLiteral("True"))
                            .toString() == QLatin1String("True");
    const int voiceTaps = ananFilterTapsForLevel(voiceAuto ? 1
        : s.value(QStringLiteral("AnanRxFilterVoiceLevel"), QStringLiteral("1")).toInt());
    const int cwTaps = ananFilterTapsForLevel(cwAuto ? 1
        : s.value(QStringLiteral("AnanRxFilterCwLevel"), QStringLiteral("1")).toInt());
    Hl2RxDsp::setOperatorFilterTaps(voiceTaps, cwTaps);
    // Build 1069: the transmit voice filter (the page's third row).
    const bool txAuto = s.value(QStringLiteral("AnanTxFilterVoiceAuto"), QStringLiteral("True"))
                            .toString() == QLatin1String("True");
    // Build 1093: the default position is 1, like the receive rows.
    const int txTaps = ananTxFilterTapsForLevel(txAuto ? 1
        : s.value(QStringLiteral("AnanTxFilterVoiceLevel"), QStringLiteral("1")).toInt());
    Hl2TxDsp::setOperatorVoiceFilterTaps(txTaps);
    qCInfo(lcHl2).noquote() << QStringLiteral("ANAN RX filter length (%1): voice %2, CW %3; digital modes fixed; "
                                              "TX voice %4")
                                   .arg(QString::fromLatin1(why))
                                   .arg(voiceTaps > 0 ? QStringLiteral("%1 taps").arg(voiceTaps) : QStringLiteral("auto"))
                                   .arg(cwTaps > 0 ? QStringLiteral("%1 taps").arg(cwTaps) : QStringLiteral("auto"))
                                   .arg(txTaps > 0 ? QStringLiteral("%1 taps").arg(txTaps) : QStringLiteral("auto"));
    for (Receiver& r : m_rx) {
        if (r.dsp)
            QMetaObject::invokeMethod(r.dsp, "refreshFilterTaps", Qt::QueuedConnection);
    }
    if (m_txDsp)
        QMetaObject::invokeMethod(m_txDsp, "refreshFilterTaps", Qt::QueuedConnection);
}

ReceiveDispatch Hl2Backend::requestRadioSetup(const RadioSetupRequest& request,
                                              const RadioSetupCompletion& completion,
                                              const RadioControlFence& current)
{
    using Field = RadioSetupRequest::Field;
    if (request.field != Field::SharpnessLevel && request.field != Field::SharpnessAuto)
        return IRadioBackend::requestRadioSetup(request, completion, current);
    if ((current && !current()) || !request.valid())
        return ReceiveDispatch::Unsupported;
    auto& s = AppSettings::instance();
    // Build 1069: the third row ("Digital" on a Flex) is the transmit voice
    // filter here; the digital modes stay as they are.
    if (request.field == Field::SharpnessLevel) {
        const SharpnessLevel v = std::get<SharpnessLevel>(request.value);
        s.setValue(v.mode == SharpnessMode::Voice ? QStringLiteral("AnanRxFilterVoiceLevel")
                   : v.mode == SharpnessMode::Cw  ? QStringLiteral("AnanRxFilterCwLevel")
                                                  : QStringLiteral("AnanTxFilterVoiceLevel"),
                   QString::number(std::clamp(v.level, 0, 3)));
        // Build 1071: a position is never Auto (the saved Auto of 1065..1070
        // goes with the first one set).
        s.setValue(v.mode == SharpnessMode::Voice ? QStringLiteral("AnanRxFilterVoiceAuto")
                   : v.mode == SharpnessMode::Cw  ? QStringLiteral("AnanRxFilterCwAuto")
                                                  : QStringLiteral("AnanTxFilterVoiceAuto"),
                   QStringLiteral("False"));
    } else {
        const SharpnessAuto v = std::get<SharpnessAuto>(request.value);
        s.setValue(v.mode == SharpnessMode::Voice ? QStringLiteral("AnanRxFilterVoiceAuto")
                   : v.mode == SharpnessMode::Cw  ? QStringLiteral("AnanRxFilterCwAuto")
                                                  : QStringLiteral("AnanTxFilterVoiceAuto"),
                   v.enabled ? QStringLiteral("True") : QStringLiteral("False"));
    }
    s.save();
    applyOperatorFilterTaps("Radio Setup -> Filters");
    if (completion)
        completion({RadioSetupReply::Kind::Accepted, 0, QString()});
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch Hl2Backend::requestSliceControl(int sliceId, const SliceControlRequest& request)
{
    using Field = SliceControlRequest::Field;
    // Build 477: a SPLIT VFO (slice 6 / 7) has no receiver of its own, and
    // this gate refused everything asked of it since 470 -- "Backend refused
    // operation tx slice" in the log: TX could not come back to it. Transmit
    // and selection are its own; the rest is its owner's (a clone).
    if (request.valid() && splitByUi(sliceId)) {
        if (request.field == Field::TxSlice) {
            if (std::get<bool>(request.value)) { setTxSlice(sliceId); }
            return ReceiveDispatch::Dispatched;
        }
        if (request.field == Field::ActiveSlice) {
            if (std::get<bool>(request.value)) { setActiveSlice(sliceId); }
            return ReceiveDispatch::Dispatched;
        }
        sliceId -= kSplitUiBase;
    }
    if (!request.valid() || !rx(ddcForSlice(sliceId))) { return ReceiveDispatch::Unsupported; }
    switch (request.field) {
    case Field::Rit: case Field::Xit: {
        const IncrementalTuning tuning = std::get<IncrementalTuning>(request.value);
        const int ddc = ddcForSlice(sliceId);
        Receiver* receiver = rx(ddc);
        const int hz = clampRitXit(request.field == Field::Rit ? "RIT" : "XIT", tuning.hz);
        const QPointer<Hl2Backend> alive(this);
        // Commit the pair before publishing. An enable echo can synchronously
        // trigger a newer request; no tail of this request may overwrite it.
        if (request.field == Field::Rit) {
            if (receiver->ritOn == tuning.enabled && receiver->ritHz == hz && hz == tuning.hz) {
                return ReceiveDispatch::Dispatched;
            }
            const bool moves = (receiver->ritOn ? receiver->ritHz : 0) != (tuning.enabled ? hz : 0);
            receiver->ritOn = tuning.enabled;
            receiver->ritHz = hz;
            logRitXit("RIT", ddc, receiver->ritOn, receiver->ritHz);
            if (moves) { retuneReceiver(ddc); }
            else { emitSliceState(ddc); }
        } else {
            if (receiver->xitOn == tuning.enabled && receiver->xitHz == hz && hz == tuning.hz) {
                return ReceiveDispatch::Dispatched;
            }
            const bool moves = (receiver->xitOn ? receiver->xitHz : 0) != (tuning.enabled ? hz : 0);
            receiver->xitOn = tuning.enabled;
            receiver->xitHz = hz;
            logRitXit("XIT", ddc, receiver->xitOn, receiver->xitHz);
            if (moves && ddc == m_txDdc) { setTxFrequency(receiver->sliceFreqHz); }
            emitSliceState(ddc);
            if (splitOfOwner(sliceId))   // build 805: the sub receiver shows the XIT on TX
                emitSplitSliceState(sliceId);
        }
        if (alive) { notifyOperatingStateChanged(); }
        break;
    }
    case Field::ActiveSlice:
        if (std::get<bool>(request.value)) { setActiveSlice(sliceId); }
        break;
    case Field::TxSlice:
        if (std::get<bool>(request.value)) { setTxSlice(sliceId); }
        break;
    case Field::TxAntenna: {
        // Build 248: the VFO flag's TX antenna = the ANT panel's (one TX
        // antenna for the radio, AppSettings "AnanTxAnt").
        const int a = ananAntennaIndex(std::get<QString>(request.value));
        if (a < 0)
            return ReceiveDispatch::Unsupported;
        setAnanAntennaSetting(QStringLiteral("AnanTxAnt"), a);
        break;
    }
    case Field::DaxChannel: case Field::RttyMark:
    case Field::RttyShift: case Field::DiglOffset: case Field::DiguOffset:
    case Field::Record: case Field::Play: case Field::FmToneMode:
    case Field::FmToneValue: case Field::FmRxToneValue: case Field::FmDtcs:
    case Field::RepeaterDirection: case Field::RepeaterOffset: case Field::TxOffset:
    case Field::FmDeviation: case Field::RfGain: case Field::Diversity:
    case Field::EscEnabled: case Field::EscGain: case Field::EscPhase:
    case Field::RepeaterRecall: case Field::Count:
        return ReceiveDispatch::Unsupported;
    }
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch Hl2Backend::requestTransmitControl(const TransmitControlRequest& request,
                                               TunePowerContext context)
{
    using Field = TransmitControlRequest::Field;
    if (!request.valid()) { return ReceiveDispatch::Unsupported; }
    switch (request.field) {
    case Field::RfPower: setTxPower(std::get<int>(request.value)); break;
    case Field::TunePower:
        if (context == TunePowerContext::Deferred) {
            if (recordTunePower(std::get<int>(request.value))) { notifyOperatingStateChanged(); }
            return ReceiveDispatch::LocalOnly;
        }
        if (context != TunePowerContext::LiveLocalCarrier || !m_tuning
            || !TxCoordinator::Command{m_tuneOperation, true}.permitsDispatch(TxCoordinator::monotonicMs())) {
            return ReceiveDispatch::Unsupported;
        }
        setTunePower(std::get<int>(request.value)); break;
    case Field::MicGain: setMicGain(std::get<int>(request.value)); break;
    case Field::CwPitch: setCwPitch(std::get<int>(request.value)); break;
    case Field::Filter: {
        const TxPassband filter = std::get<TxPassband>(request.value);
        setTxFilter(filter.lowHz, filter.highHz); break;
    }
    // ClientComp and the host keyer consume the model's local notifications.
    case Field::ProcessorEnabled: case Field::ProcessorLevel:
        if (const auto* p = std::get_if<ProcessorSetting>(&request.value))
            applyCodecProcessor(p->enabled, p->level);
        return ReceiveDispatch::LocalOnly;
    case Field::MonitorEnabled: case Field::MonitorLevel:
        if (const auto* m = std::get_if<MonitorSetting>(&request.value)) {
            m_monEnabled = m->enabled;
            m_monLevel = std::clamp(m->level, 0, 100);
            ananUpdateMonWanted();
            qInfo() << "Hl2Backend: ANAN MON" << (m_monEnabled ? "on" : "off")
                    << "level" << m_monLevel;
        }
        return ReceiveDispatch::LocalOnly;
    case Field::CwSpeed: case Field::CwBreakIn: case Field::CwDelay:
    case Field::CwSidetone: case Field::CwIambic: case Field::CwIambicMode:
    case Field::CwSwap: case Field::CwMonitorGain: case Field::CwMonitorPan:
        return ReceiveDispatch::LocalOnly;
    case Field::MicInput:
        return std::get<QString>(request.value) == QLatin1String("PC")
            ? ReceiveDispatch::LocalOnly : ReceiveDispatch::Unsupported;
    case Field::TuneMode: {
        // ANAN fork build 975 (operator, 04.12: "the two-tone in the TUNE
        // button's right-click options does not work -- fix it"): it was
        // refused here (a Flex radio setting). Kept for the next TUNE and
        // echoed so the menu's check marks follow.
        const auto* mode = std::get_if<QString>(&request.value);
        if (!mode)
            return ReceiveDispatch::Unsupported;
        m_tuneTwoTone = (*mode == QLatin1String("two_tone"));
        qInfo() << "Hl2Backend: ANAN TUNE mode" << (m_tuneTwoTone ? "two-tone" : "single carrier");
        TransmitDelta delta;
        delta.tuneMode = m_tuneTwoTone ? QStringLiteral("two_tone") : QStringLiteral("single_tone");
        emit transmitChanged(delta);
        return ReceiveDispatch::LocalOnly;
    }
    case Field::MicAccessory: case Field::Dax:
    case Field::VoxEnabled:
    case Field::VoxLevel: case Field::VoxDelay: case Field::MicBoost:
    case Field::MicBias: case Field::AmCarrier: case Field::ExpanderEnabled:
    case Field::ExpanderLevel: case Field::CwlEnabled: case Field::TxProfile:
    case Field::MicProfile: case Field::ApdEnabled: case Field::ApdSampler:
    case Field::ApdReset: case Field::AtuMemories: case Field::AtuClear:
    case Field::PttMicOverride: case Field::Count:
        return ReceiveDispatch::Unsupported;
    }
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch Hl2Backend::requestSliceDsp(int sliceId, const SliceDspRequest& request)
{
    if (splitByUi(sliceId))
        sliceId -= kSplitUiBase;   // build 477: the SPLIT VFO is a clone of its owner
    if (!request.valid() || !rx(ddcForSlice(sliceId))) {
        return ReceiveDispatch::Unsupported;
    }
    switch (request.feature) {
    case SliceDspRequest::Feature::Nb:
        setSliceNoiseBlanker(sliceId, request.requestedBlanker(), request.level, request.fill);
        break;
    case SliceDspRequest::Feature::Apf:
        setSliceApf(sliceId, request.enabled, request.level);
        break;
    case SliceDspRequest::Feature::Anf:
        // ANAN port: WDSP's ANF runs on this host, like the APF and the blanker.
        setSliceAnf(sliceId, request.enabled, request.level);
        break;
    default:
        return ReceiveDispatch::Unsupported;
    }
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch Hl2Backend::requestSliceSquelch(int sliceId, const SliceSquelchRequest& request)
{
    if (request.kind != SliceSquelchRequest::Kind::Manual) {
        return ReceiveDispatch::Unsupported;
    }
    if (splitByUi(sliceId))
        sliceId -= kSplitUiBase;   // build 477: the SPLIT VFO is a clone of its owner
    if (!request.valid() || !rx(ddcForSlice(sliceId))) {
        return ReceiveDispatch::Unsupported;
    }
    setSliceSquelch(sliceId, request.enabled, request.level);
    return ReceiveDispatch::Dispatched;
}

ReceiveDispatch Hl2Backend::requestSliceAudio(int sliceId, const SliceAudioRequest& request)
{
    // Build 477: the SPLIT VFO's balance is its own (this gate refused it:
    // "Backend refused operation receive audio", so both VFOs stayed in the
    // centre); its volume and mute are its owner's.
    if (request.valid() && request.origin == SliceAudioRequest::Origin::Operator && splitByUi(sliceId)) {
        if (request.field == SliceAudioRequest::Field::Pan) {
            setSliceAudioPan(sliceId, request.value);
            return ReceiveDispatch::Dispatched;
        }
        if (request.field == SliceAudioRequest::Field::Gain) {   // build 486: its own volume
            SplitVfo* sp = splitByUi(sliceId);
            sp->gain = std::clamp(request.value, 0, 100) / 100.0f;
            pushSplitBalance(sliceId - kSplitUiBase);
            emitSplitSliceState(sliceId - kSplitUiBase);
            return ReceiveDispatch::Dispatched;
        }
        sliceId -= kSplitUiBase;
    }
    if (!request.valid() || request.origin != SliceAudioRequest::Origin::Operator
        || !rx(ddcForSlice(sliceId))) {
        return ReceiveDispatch::Unsupported;
    }
    switch (request.field) {
    case SliceAudioRequest::Field::Gain: setSliceAudioGain(sliceId, request.value); break;
    case SliceAudioRequest::Field::Mute: setSliceAudioMute(sliceId, request.value != 0); break;
    case SliceAudioRequest::Field::Pan: setSliceAudioPan(sliceId, request.value); break;
    }
    return ReceiveDispatch::Dispatched;
}

void Hl2Backend::setSliceApf(int sliceId, bool on, int level)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    // Per receiver, like the blanker: two receivers on two CW signals can
    // want different peaking, and the slice model holds it per slice.
    r->apfOn = on;
    r->apfLevel = qBound(0, level, 100);
    pushApf(*r);
    emitSliceState(ddc);
    notifyOperatingStateChanged();
}

void Hl2Backend::setSliceAnf(int sliceId, bool on, int level)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    r->anfOn = on;
    r->anfLevel = qBound(0, level, 100);
    pushAnf(*r);
    emitSliceState(ddc);
    notifyOperatingStateChanged();
}

void Hl2Backend::requestSliceAgc(int sliceId, const SliceAgcRequest& request)
{
    ananUnkeyEvent(QStringLiteral("requestSliceAgc"));
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (request.field != SliceAgcRequest::Field::OffLevel) {
        // A recalled AGC mode is a stored value, not the operator's choice, so
        // DIGU/DIGL keep the AGC they run (#6142). The slice optimistically
        // shows the stored mode; the echo puts back what the receiver holds.
        // The echo must stay synchronous: the threshold recall that follows
        // reads the slice's mode, and a stale one would clear the held AGC.
        if (r && request.field == SliceAgcRequest::Field::Mode
            && request.origin == SliceAgcRequest::Origin::Recall
            && isDigitalDataMode(r->mode)) {
            emitSliceState(ddc);
            return;
        }
        IRadioBackend::requestSliceAgc(sliceId, request);
        return;
    }
    if (!r)
        return;
    // Pushed in every AGC mode: WDSP applies the fixed gain only in its mode 0
    // (wcpAGC.c xwcpagc), so a level set before AGC goes off lands when it does.
    r->agcOffLevel = qBound(0, request.offLevel, 100);
    pushAgcOffLevel(*r);
    emitSliceState(ddc);
    // Remembered per receiver and captured, as the AGC pair is.
    rememberAgcOffLevel(ddc, r->agcOffLevel);
    m_agcOffLevelsLive = true;
    notifyOperatingStateChanged();
}

int Hl2Backend::rememberedAgcOffLevel(int receiverIndex) const
{
    return receiverIndex >= 0 && receiverIndex < m_agcOffLevels.size()
               ? m_agcOffLevels.at(receiverIndex) : -1;
}

void Hl2Backend::rememberAgcOffLevel(int receiverIndex, int level)
{
    if (receiverIndex < 0 || receiverIndex >= kMaxReceivers)
        return;
    while (m_agcOffLevels.size() <= receiverIndex)
        m_agcOffLevels.append(-1);
    m_agcOffLevels[receiverIndex] = level;
}

void Hl2Backend::setSliceSquelch(int sliceId, bool on, int level)
{
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    // Per receiver, like the blanker. Not filtered by mode: the pair is stored
    // whatever the mode, and WdspChannel decides which stage (if any) carries
    // it and moves it on every mode change, so the result does not depend on
    // the order mode and squelch were set in.
    r->squelchOn = on;
    r->squelchLevel = qBound(0, level, 100);
    pushSquelch(*r);
    emitSliceState(ddc);
    notifyOperatingStateChanged();
}

void Hl2Backend::setSliceAudioMute(int sliceId, bool mute)
{
    Receiver* r = rx(ddcForSlice(sliceId));
    if (!r || r->audioMuted == mute)
        return;
    r->audioMuted = mute;
    // Drop what this receiver had already queued for the mix. Those blocks are
    // older than the mute and would play out after it — a mute with a tail is
    // indistinguishable from a mute that did not take.
    const int ddc = ddcForSlice(sliceId);
    if (ddc >= 0 && static_cast<std::size_t>(ddc) < m_mixPending.size())
        m_mixPending[static_cast<std::size_t>(ddc)].clear();
    for (auto& q : m_mixPendingSub)   // build 513: the mute is the pair's
        q.clear();
    pushAudioMix();   // build 373: a receiver out of the mix has its queue dropped there
    ananPushCodecMix();   // build 513: and the codec's mixer at once
    qCDebug(lcHl2) << "HL2: slice" << sliceId << (mute ? "muted" : "unmuted");
    emitSliceState(ddc);
}

void Hl2Backend::setSliceAudioGain(int sliceId, int gainPercent)
{
    Receiver* r = rx(ddcForSlice(sliceId));
    if (!r)
        return;
    // 0..100 -> 0.0..1.0 LINEAR, matching what a Flex does with audio_level
    // rather than inventing a dB curve here. Unity at 100 keeps a single
    // unmuted slice at exactly the level it has today.
    const float scaled = std::clamp(gainPercent, 0, 100) / 100.0f;
    if (r->audioGain == scaled) {
        return;
    }
    r->audioGain = scaled;
    pushAudioMix();   // build 373 (build 513: this receiver's fader only -- its sub receiver has its own)
    emitSliceState(ddcForSlice(sliceId));
    notifyOperatingStateChanged();
}

void Hl2Backend::setSliceAudioPan(int sliceId, int panPercent)
{
    if (SplitVfo* sp = splitByUi(sliceId)) {
        // Build 471: the SPLIT receiver's balance in the owner's stereo pair.
        sp->panPercent = std::clamp(panPercent, 0, 100);
        pushSplitBalance(sliceId - kSplitUiBase);
        emitSplitSliceState(sliceId - kSplitUiBase);
        return;
    }
    Receiver* r = rx(ddcForSlice(sliceId));
    if (!r)
        return;
    const int clamped = std::clamp(panPercent, 0, 100);
    if (clamped == r->audioPanPercent) {
        return;
    }
    r->audioPanPercent = clamped;
    pushAudioMix();   // build 373 (build 513: this receiver's balance only)
    notifyOperatingStateChanged();
}

void Hl2Backend::setActiveSlice(int sliceId)
{
    // Build 496 (operator, 18.11: "whichever receiver is active is the one
    // controlled, the usual way"): a SPLIT VFO can be the active VFO. Inside
    // the backend its receiver stays the active receiver; towards the client
    // the pair shows exactly one active slice (SplitVfo::active).
    if (SplitVfo* sp = splitByUi(sliceId)) {
        const int ownerUi = sliceId - kSplitUiBase;
        const int ownerDdc = ddcForSlice(ownerUi);
        if (!rx(ownerDdc))
            return;
        if (ownerDdc != m_activeDdc)
            setActiveSlice(ownerUi);
        for (SplitVfo& o : m_splits)
            o.active = false;
        sp->active = true;
        emitSliceState(ownerDdc);   // the receiver (now not active) and its SPLIT VFO
        return;
    }
    for (SplitVfo& o : m_splits)
        o.active = false;
    const int ddc = ddcForSlice(sliceId);
    if (!rx(ddc)) {
        qCWarning(lcHl2) << "HL2: cannot activate slice" << sliceId << "— no such receiver";
        return;
    }
    if (ddc == m_activeDdc) {
        // Confirm rather than return silently, for the same reason setTxSlice
        // does: the asker may believe otherwise, and an unanswered request
        // leaves that disagreement standing.
        emitSliceState(ddc);
        return;
    }

    const int previous = m_activeDdc;
    m_activeDdc = ddc;

    // BOTH slices, old and new. Publishing only the new one would leave two
    // slices claiming to be active, which is the bug this exists to fix — the
    // client would keep resolving to whichever it looked at first, and the RX
    // Controls applet would stay pointed at a receiver the operator had left.
    emitSliceState(previous);
    emitSliceState(ddc);
}

void Hl2Backend::setTxSlice(int sliceId)
{
    // Build 470: transmit on the SPLIT VFO, or back off it.
    if (isSplitUi(sliceId)) {
        SplitVfo* sp = splitByUi(sliceId);
        if (!sp)
            return;
        const int ownerUi = sliceId - kSplitUiBase;
        const int ownerDdc = ddcForSlice(ownerUi);
        if (!rx(ownerDdc))
            return;
        if (m_txDdc != ownerDdc)
            setTxSlice(ownerUi);
        for (SplitVfo& o : m_splits)
            o.tx = false;
        sp->tx = true;
        qCInfo(lcHl2) << "ANAN: transmit on the SPLIT VFO of receiver" << ownerUi + 1 << ","
                      << sp->freqHz << "Hz";
        setTxFrequency(sp->freqHz);
        emitSliceState(ownerDdc);
        return;
    }
    {
        bool wasOnSplit = false;
        for (SplitVfo& o : m_splits) {
            wasOnSplit = wasOnSplit || (o.on && o.tx);
            o.tx = false;
        }
        if (wasOnSplit) {
            if (const Receiver* r = rx(ddcForSlice(sliceId)); r && ddcForSlice(sliceId) == m_txDdc)
                setTxFrequency(r->sliceFreqHz);
        }
    }
    const int ddc = ddcForSlice(sliceId);
    const Receiver* r = rx(ddc);
    if (!r) {
        qCWarning(lcHl2) << "HL2: cannot move transmit to slice" << sliceId
                         << "— no such receiver";
        return;
    }
    if (ddc == m_txDdc) {
        // Already ours — but CONFIRM it rather than returning silently. The
        // asker may believe otherwise (a client that restored its own state, a
        // model seeded from somewhere else), and a request answered with
        // nothing leaves that disagreement standing. Republishing costs one
        // signal and makes the backend's answer the one that survives.
        emitSliceState(ddc);
        return;
    }

    const int previous = m_txDdc;
    m_txDdc = ddc;
    qCInfo(lcHl2) << "HL2: transmit moves from DDC" << previous << "to" << ddc
                  << "(slice" << sliceId << ")";

    // Everything transmit-shaped follows the new owner. The TX NCO is a separate
    // register from any RX DDC and nothing reads it back, so leaving it on the
    // old receiver's frequency would key on the wrong band with nothing to say
    // so — the exact failure §14 records from the first bring-up.
    setTxFrequency(r->sliceFreqHz);
    // Band memory follows TRANSMIT (PR #4619 review, Ozy311 finding 2):
    // moving TX from a 40 m receiver to a 20 m receiver must apply 20 m's
    // remembered drive/LNA and re-key later edits — the band key belongs to
    // the transmit-owning slice, not to whichever slice tuned last.
    applyPerBandStateFor(r->sliceFreqHz, "tx slice move");
    applyPowerGroupFor(r->mode, "tx slice move");   // build 451
    if (m_txDsp) {
        QMetaObject::invokeMethod(m_txDsp, "setMode", Qt::QueuedConnection,
            Q_ARG(WdspChannel::Mode, modeFromString(r->mode)));
        pushTxPassband(r->mode);
    }
    pushTxCompressor();   // build 1165: off for the FTX receiver's transmission only
    m_ftxMicHoldIo.store(m_ftxDdc >= 0 && m_ftxDdc == m_txDdc, std::memory_order_relaxed);   // build 1165
    ftx::FtxBridge::instance().txOwner.store(m_ftxDdc >= 0 && m_ftxDdc == m_txDdc,
                                             std::memory_order_relaxed);   // build 1167
    // The band filter's keyed-TX override follows m_txDdc, so re-evaluate it.
    applyBandFilter("tx slice");
    publishWideState();

    // Republish BOTH slices: the one that lost transmit and the one that gained
    // it. Publishing only the new one would leave the old indicator lit, and two
    // slices claiming transmit is worse than none — the interlock would find
    // whichever was selected.
    emitSliceState(previous);
    emitSliceState(ddc);
    notifyOperatingStateChanged();
}

// Manual notch filters: WDSP notches on this host that behave like a Flex TNF
// (absolute RF frequency, stay put while tuning). Every mutation applies to
// every receiver: a notch belongs to the band, not one slice.

int Hl2Backend::notchIndexFor(int notchId) const
{
    for (std::size_t index = 0; index < m_notches.size(); ++index) {
        if (m_notches[index].id == notchId)
            return static_cast<int>(index);
    }
    return -1;
}

void Hl2Backend::pushNotchTune(const Receiver& r)
{
    // The true NCO frequency, not ncoCommandHz(). WDSP places a notch at
    // fcenter - (tunefreq + shift), with shift in the commanded domain and
    // centres in true RF Hz; the residual is e * (fcenter - ncoTrue), under
    // 10 Hz at ±50 ppm and a 384 kHz span edge, against a 50 Hz notch floor.
    // ncoCommandHz() would leave e * fcenter (~7 Hz at 7 MHz).
    if (r.dsp)
        QMetaObject::invokeMethod(r.dsp, "setNotchTuneFrequency", Qt::QueuedConnection,
            Q_ARG(double, r.ncoHz));
}

void Hl2Backend::pushNoiseBlanker(const Receiver& r)
{
    if (!r.dsp)
        return;
    // Sent even when OFF, and that is the point: a chain rebuilt while the
    // operator had the blanker off is already off, but a chain rebuilt after
    // they turned it off during a previous connect is not necessarily, and an
    // unconditional push is the only version with no such case to reason about.
    QMetaObject::invokeMethod(r.dsp, "setNoiseBlanker", Qt::QueuedConnection,
        Q_ARG(WdspChannel::NoiseBlanker, AetherSDR::toWdsp(r.nbKind)),
        Q_ARG(int, r.nbLevel),
        Q_ARG(WdspChannel::NoiseBlankerFill, AetherSDR::toWdsp(r.nbFill)));
}

void Hl2Backend::pushApf(const Receiver& r)
{
    if (!r.dsp)
        return;
    // The centre is the pitch, not the BFO: the peaking filter runs on the
    // demodulated audio, where both CWU and CWL come out at +pitch. Hl2RxDsp
    // decides from its own mode whether the stage runs, so this is safe to
    // send in any mode and is sent unconditionally, like the blanker.
    QMetaObject::invokeMethod(r.dsp, "setApf", Qt::QueuedConnection,
        Q_ARG(bool, r.apfOn), Q_ARG(int, r.apfLevel),
        Q_ARG(double, static_cast<double>(m_cwPitchHz)));
}

void Hl2Backend::pushAnf(const Receiver& r)
{
    if (!r.dsp)
        return;
    // Sent in any mode: Hl2RxDsp runs the stage only in the voice modes and
    // holds the request through the others.
    QMetaObject::invokeMethod(r.dsp, "setAnf", Qt::QueuedConnection,
        Q_ARG(bool, r.anfOn), Q_ARG(int, r.anfLevel));
}

void Hl2Backend::pushAgcOffLevel(const Receiver& r)
{
    ananUnkeyEvent(QStringLiteral("pushAgcOffLevel"));
    if (!r.dsp)
        return;
    QMetaObject::invokeMethod(r.dsp, "setAgcOffLevel", Qt::QueuedConnection,
        Q_ARG(int, r.agcOffLevel));
}

void Hl2Backend::pushSquelch(const Receiver& r)
{
    if (!r.dsp)
        return;
    // Sent even when OFF — see pushNoiseBlanker().
    QMetaObject::invokeMethod(r.dsp, "setSquelch", Qt::QueuedConnection,
        Q_ARG(bool, r.squelchOn), Q_ARG(int, r.squelchLevel),
        Q_ARG(double, m_dbRef.levelSquelchOffsetDb()));
}

void Hl2Backend::seedNotches(const Receiver& r)
{
    if (!r.dsp)
        return;
    // Tune frequency before the notches: the centres are absolute, so a notch
    // placed against a tune frequency of zero lands ~7 MHz away from where it
    // was asked for.
    pushNotchTune(r);
    // Replace, never append: this runs on every linkUp, including linkUps
    // after EP6 silence where the DSP objects survive, so seeding must be
    // idempotent or WDSP's positional notch indices drift from m_notches.
    QMetaObject::invokeMethod(r.dsp, "clearNotches", Qt::QueuedConnection);
    for (std::size_t index = 0; index < m_notches.size(); ++index) {
        const NotchRecord& notch = m_notches[index];
        QMetaObject::invokeMethod(r.dsp, "addNotch", Qt::QueuedConnection,
            Q_ARG(int, static_cast<int>(index)), Q_ARG(double, notch.centerHz),
            Q_ARG(double, notch.widthHz), Q_ARG(bool, notch.active));
    }
    QMetaObject::invokeMethod(r.dsp, "setNotchesEnabled", Qt::QueuedConnection,
        Q_ARG(bool, m_notchesEnabled));
}

void Hl2Backend::createNotch(double centerHz, double widthHz)
{
    if (centerHz <= 0.0 || !std::isfinite(centerHz) || !std::isfinite(widthHz))
        return;
    if (static_cast<int>(m_notches.size()) >= capabilities().maxNotchFilters)
        return;
    // Clamped to what the RX chain can actually produce, and reported back at
    // the clamped value — so the panadapter draws the notch the operator is
    // hearing rather than the one they asked for. WDSP would widen it silently.
    const double width = std::max(widthHz, Hl2RxDsp::kMinNotchWidthHz);

    NotchRecord notch;
    notch.id = m_nextNotchId++;
    notch.centerHz = centerHz;
    notch.widthHz = width;
    notch.active = true;
    // Append, so the new notch's WDSP index is the old size on every receiver.
    const int index = static_cast<int>(m_notches.size());
    m_notches.push_back(notch);

    for (const Receiver& r : m_rx) {
        if (!r.dsp)
            continue;
        // Re-assert the axis before every placement rather than trusting that
        // some earlier setup path did it. It is one cheap queued call that WDSP
        // no-ops when unchanged, and the failure it prevents is silent: a notch
        // measured from a stale tune frequency lands outside the passband and
        // is dropped without an error, while still reading back as present.
        pushNotchTune(r);
        QMetaObject::invokeMethod(r.dsp, "addNotch", Qt::QueuedConnection,
            Q_ARG(int, index), Q_ARG(double, notch.centerHz),
            Q_ARG(double, notch.widthHz), Q_ARG(bool, notch.active));
    }

    // The id is minted HERE, so nothing above knows about this notch until it
    // is told. Same contract as a Flex, where the radio assigns the id and
    // reports it back as status.
    AetherSDR::NotchDelta delta;
    delta.centerHz = notch.centerHz;
    delta.widthHz = notch.widthHz;
    delta.active = notch.active;
    emit notchChanged(notch.id, delta);
    notifyOperatingStateChanged();
}

void Hl2Backend::setNotch(int notchId, const AetherSDR::NotchDelta& delta)
{
    const int index = notchIndexFor(notchId);
    if (index < 0)
        return;
    NotchRecord& notch = m_notches[static_cast<std::size_t>(index)];

    // depth and permanent are deliberately ignored rather than approximated.
    // A WDSP notch is a full null with no depth, and there is nowhere in an HL2
    // for a "permanent" notch to persist — capabilities().notchHasDepth is
    // false so the UI never offers the first, and the second is a Flex concept
    // the seam simply carries past us.
    if (delta.centerHz && std::isfinite(*delta.centerHz))
        notch.centerHz = *delta.centerHz;
    if (delta.widthHz && std::isfinite(*delta.widthHz))
        notch.widthHz = std::max(*delta.widthHz, Hl2RxDsp::kMinNotchWidthHz);
    if (delta.active)
        notch.active = *delta.active;

    // A combined centre+width delta lands as ONE edit here, which matters in a
    // way it does not on a Flex: each edit rebuilds the whole multi-bandpass
    // filter mask, and a panadapter drag delivers these ~30 times a second.
    // Nothing builds that combined delta yet — SpectrumWidget emits move and
    // width separately — so a diagonal drag still pays for two rebuilds. See
    // NotchDelta.h.
    for (const Receiver& r : m_rx) {
        if (r.dsp)
            QMetaObject::invokeMethod(r.dsp, "editNotch", Qt::QueuedConnection,
                Q_ARG(int, index), Q_ARG(double, notch.centerHz),
                Q_ARG(double, notch.widthHz), Q_ARG(bool, notch.active));
    }

    // Echo the APPLIED values, which may differ from what was asked (width
    // clamping). Reporting the request instead would let the overlay drift away
    // from the audio a little more with every drag.
    AetherSDR::NotchDelta applied;
    applied.centerHz = notch.centerHz;
    applied.widthHz = notch.widthHz;
    applied.active = notch.active;
    emit notchChanged(notch.id, applied);
    notifyOperatingStateChanged();
}

void Hl2Backend::removeNotch(int notchId)
{
    const int index = notchIndexFor(notchId);
    if (index < 0)
        return;
    // Erase here and in WDSP by the SAME index, which is what keeps position
    // and identity in step: both sides close the gap, so every surviving
    // notch's index shifts down by one on both sides at once.
    m_notches.erase(m_notches.begin() + index);
    for (const Receiver& r : m_rx) {
        if (r.dsp)
            QMetaObject::invokeMethod(r.dsp, "removeNotch", Qt::QueuedConnection,
                Q_ARG(int, index));
    }
    emit notchRemoved(notchId);
    notifyOperatingStateChanged();
}

void Hl2Backend::setNotchesEnabled(bool on)
{
    m_notchesEnabled = on;
    for (const Receiver& r : m_rx) {
        if (r.dsp)
            QMetaObject::invokeMethod(r.dsp, "setNotchesEnabled", Qt::QueuedConnection,
                Q_ARG(bool, on));
    }
}

// Intent ignored — the HL2's DDC window is independent of any slice.
void Hl2Backend::setPanCenter(const QString& panId, double hz, PanCenterIntent intent)
{
    ananUnkeyEvent(QStringLiteral("setPanCenter %1 Hz").arg(hz, 0, 'f', 0));
    // The slice does NOT move with the window -- that is the point of keeping
    // the two separate.
    if (hz <= 0.0)
        return;
    const int ddc = ddcForPan(panId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    // A drag delivers a centre command every 33 ms.
    if (hz == panCenterHz(*r))
        return;
    // Build 326: CTUN OFF -- dragging the panadapter tunes the receiver (the
    // filter stays in the middle), as Thetis does with CTUN off.
    if (r->ctunOff && intent == PanCenterIntent::Drag) {
        if (const auto* ids = m_ids.byDdc(ddc)) {
            const double ritHz = rxTunedHz(*r) - r->sliceFreqHz;
            const double mid = (r->filterLowHz + r->filterHighHz) / 2.0;
            setSliceFrequency(ids->uiNumber, std::round(hz - mid - ritHz));
        }
        return;
    }
    // The operator placed the centre: it is theirs now, not RIT's to undo.
    r->ncoMovedForRit = false;

    // ANAN port (build 209; operator: "while dragging the panadapter the bins
    // go jelly-like and lag, the audio distorts"). Every drag step used to
    // retune the DDC: the radio's IQ arrives on the new NCO a few ms after
    // the command, while the WDSP shift and the spectrum's axis moved at
    // once -- the audio was off-tune for those ms ~30 times a second, and
    // the trace averaged frames of two axes. Now the view moves inside the
    // band the DDC already captures (the FFT is cropped elsewhere; nothing
    // is retuned), as long as it fits; the DDC moves only when the view
    // would leave it, and then with a lead, so the drag goes on for a while
    // before the next move. During the drag the view may use the DDC
    // filter's roll-off edges (kDragReach of the rate); once the drag stops,
    // settlePanViews() brings it back inside the clean 80 %.
    // Build 929: the Micron's band scope is good to its edges.
    const double kDragReach = m_micron.load(std::memory_order_relaxed) ? 1.0 : 0.96;
    const double rate = panRateHz();
    const double view = panViewHz(*r);
    // Build 327 (operator, 12.11): build 325 sent every non-drag centre
    // (Center Lock, a reveal, a zoom's centre) straight to an NCO move once
    // past the clean 80 % -- at full span that is every click, a hard retune
    // of the receiver with no TCI involved. Back to the build 209 behaviour
    // for all intents: the view moves inside the captured band, the NCO only
    // when it must. The TCI case has its own receiver CTUN OFF (build 326),
    // which does not come through here.
    const double reach = std::max(0.0, (rate * kDragReach - view) / 2.0);
    if (std::abs(hz - r->ncoHz) <= reach) {
        r->viewOffsetHz = hz - r->ncoHz;
        r->viewForNcoHz = r->ncoHz;
    } else if (intent == PanCenterIntent::Drag) {
        const double dir = hz > panCenterHz(*r) ? 1.0 : -1.0;
        // The view lands near the trailing side of the new band.
        moveNcoForView(ddc, *r, hz + dir * reach * 0.8, hz);
    } else {
        // ANAN fork build 364 (operator, 13.11: "while I zoom the picture is
        // redrawn many times a second and the audio clicks"; the build 359 log
        // counted 92 NCO moves adding up to 0 Hz). A zoom sends its centre
        // with every step, and the lead above is made for a DRAG: it parks
        // the view at the edge of the captured band, on the side the centre
        // last moved to. In a zoom the centre barely moves, so that side was
        // arbitrary, and each step that widened the view pushed it out of the
        // band again -- the receiver was retuned to and fro on every other
        // step, each time with the audio dip and a restart of the spectrum
        // window that go with a retune. A centre that came with a zoom puts
        // the NCO ON the view: a view centred on the NCO fits at any width,
        // so the steps that follow need no further move.
        moveNcoForView(ddc, *r, hz, hz);
    }
    // ANAN fork build 651 (operator, 23.11: "dragging the panadapter the
    // filter goes far off and I still hear reception from there" -- an alias:
    // the receiver had left the band the radio captures; "bounce it back as
    // tuning does, to 70 %"). A drag that takes the receiver to the edge of
    // the view retunes it to kEdgeBounceFraction of the half view from the
    // centre, on the side of that edge (build 652), so it stays inside the
    // view, and so inside the captured band.
    // Build 653: not in a Center Lock drag step -- there the receiver is set
    // to the view's centre right after this.
    // ANAN fork build 663 (operator, 23.11: "the filter bounces when it goes
    // OFF the screen -- we made it fire before the edge"; dragging the
    // panadapter with the right button). OUR ERROR: build 656 moved the
    // trigger before the edge for TUNING only; the drag kept the build 651
    // test (the receiver past the edge). Now the same as tuning: the
    // filter's outer edge past kEdgeBounceTrigger of the half view.
    // Build 954: not while setSliceFrequency moves the view for its own edge
    // jump (m_sliceEdgeBounce) -- that receiver is where it was tuned.
    if (intent == PanCenterIntent::Drag && !m_lockDragStep && !m_sliceEdgeBounce) {
        const double viewCenterHz = panCenterHz(*r);
        const double halfViewHz = panViewHz(*r) / 2.0;
        const double triggerHz = halfViewHz * kEdgeBounceTrigger;
        const double rightOffHz = r->sliceFreqHz + std::max(r->filterLowHz, r->filterHighHz) - viewCenterHz;
        const double leftOffHz = r->sliceFreqHz + std::min(r->filterLowHz, r->filterHighHz) - viewCenterHz;
        const int side = rightOffHz > triggerHz ? 1 : (leftOffHz < -triggerHz ? -1 : 0);
        if (halfViewHz > 0.0 && side != 0) {
            // Build 954: the FILTER lands -- its middle at kEdgeBounceFraction
            // of the half view on that side, the whole of it inside the
            // triggers where it fits (one wider than that: centred). The
            // dial there put a wide filter past the edge again.
            const double fLoHz = std::min(r->filterLowHz, r->filterHighHz);
            const double fHiHz = std::max(r->filterLowHz, r->filterHighHz);
            const double fMidHz = (fLoHz + fHiHz) / 2.0;
            double dialHz = viewCenterHz + side * halfViewHz * kEdgeBounceFraction - fMidHz;
            const double minDialHz = viewCenterHz - triggerHz - fLoHz;
            const double maxDialHz = viewCenterHz + triggerHz - fHiHz;
            dialHz = minDialHz <= maxDialHz ? std::clamp(dialHz, minDialHz, maxDialHz)
                                            : viewCenterHz - fMidHz;
            const double newHz = std::round(dialHz / 10.0) * 10.0;
            if (const auto* ids = m_ids.byDdc(ddc)) {
                qCInfo(lcHl2).nospace() << "ANAN: drag took receiver " << ids->uiNumber
                                        << " to the view's edge -- bounced to " << newHz << " Hz";
                setSliceFrequency(ids->uiNumber, newHz);
            }
        }
    }
    if (!m_panSettleTimer) {
        m_panSettleTimer = new QTimer(this);
        m_panSettleTimer->setSingleShot(true);
        m_panSettleTimer->setInterval(400);
        connect(m_panSettleTimer, &QTimer::timeout, this, [this] { settlePanViews(); });
    }
    m_panSettleTimer->start();
    // Panning one receiver can move it onto another band, which changes what the
    // SHARED filter board should be doing. Re-evaluate across every receiver.
    applyBandFilter("pan");
    publishWideState();
    emitPanState(ddc);
    notifyOperatingStateChanged();
}

void Hl2Backend::moveNcoForView(int ddc, Receiver& r, double newNcoHz, double viewCenterHz)
{
    newNcoHz = std::round(newNcoHz);
    if (newNcoHz <= 0.0 || newNcoHz == r.ncoHz)
        return;
    const double ncoDeltaHz = newNcoHz - r.ncoHz;
    // ANAN fork build 557 (operator, 20.11, after 551: "I still see jerks and
    // the whole panadapter recalculated while I drag"). OUR ERROR, of build
    // 334: the average was dropped on any NCO move of more than half the
    // span, taken for "a jump elsewhere". A DRAG makes exactly such moves
    // whenever the view is narrower than 40 % of the rate: the lead is
    // 1.8 * (0.96 * rate - view) / 2, past rate / 2 from view < 0.404 * rate
    // -- every zoomed-in drag, at any rate; at 48 kHz that is every 15-40 kHz
    // dragged. Each dropped the whole picture and built it anew, and build
    // 551's held frame was switched off for the same moves. But the view a
    // drag moves the NCO for lies INSIDE the band captured before the move
    // (that is why the move was needed only now): its bins are all there in
    // the shifted average. Dropped only when the view really is somewhere
    // the receiver did not see.
    const double rateHz = panRateHz();
    const bool viewWasCaptured =
        rateHz > 0.0 && std::abs(viewCenterHz - r.ncoHz) + panViewHz(r) / 2.0 <= rateHz / 2.0;
    const bool freshStart = std::abs(ncoDeltaHz) > rateHz / 2.0 && !viewWasCaptured;
    panMoveDiagMove(ddc, ncoDeltaHz);   // build 359
    r.ncoHz = newNcoHz;
    r.viewOffsetHz = viewCenterHz - newNcoHz;
    r.viewForNcoHz = newNcoHz;
    if (m_metis)
        QMetaObject::invokeMethod(m_metis, "setRxFrequencyHz", Qt::QueuedConnection,
            Q_ARG(int, ddc),
            Q_ARG(std::uint32_t, ncoCommandHz(newNcoHz)));
    // The NCO moved, so the notch axis has to move with it. See the note at the
    // matching site in setSliceFrequency.
    pushNotchTune(r);
    if (r.dsp) {
        // The shift and the spectrum axis move with the NCO; ncoMoved() also
        // covers the IQ still in flight on the old NCO (audio dip, spectrum
        // skip). A jump of more than half the span starts the average afresh.
        QMetaObject::invokeMethod(r.dsp, "setShift", Qt::QueuedConnection,
            Q_ARG(double, rxShiftHz(r)));
        // Build 334 (operator, 12.11): build 332 dropped the average on every
        // NCO move -- visible as needless FFT restarts while dragging. Back to
        // dropping it only on a jump of more than half the span.
        if (freshStart)
            dropPanAverage(r);
        // MicronSDR branch, build 925: the "NCO" is the band scope's centre --
        // the receiver's I/Q did not move, so no dip for IQ in flight.
        if (!m_micron.load(std::memory_order_relaxed))
            QMetaObject::invokeMethod(r.dsp, "ncoMoved", Qt::QueuedConnection,
                                      Q_ARG(double, ncoDeltaHz), Q_ARG(bool, !freshStart));
    }
    if (m_micron.load(std::memory_order_relaxed))
        pushMicronScope(r);
}

void Hl2Backend::panMoveDiagMove(int ddc, double deltaHz)
{
    if (ddc < 0 || ddc > 1)
        return;
    PanMoveDiag& d = m_panMoveDiag[ddc];
    if (!d.active) {
        d = PanMoveDiag();
        d.active = true;
        d.clock.start();
        d.floorBefore = anan::AnanUiState::instance().shownFloorDbm[ddc];
        d.attBefore = ananRxAtt(ddc);
    }
    d.lastMoveMs = d.clock.elapsed();
    ++d.moves;
    d.totalHz += deltaHz;
    if (d.points.size() < 6000)
        d.points += QStringLiteral(" [%1:move %2]").arg(d.lastMoveMs).arg(deltaHz, 0, 'f', 0);
}

void Hl2Backend::panMoveDiagFrame(int ddc, const std::vector<float>& bins, std::size_t first,
                                  std::size_t keep, double dispOff, int unsettledLo, int unsettledHi)
{
    if (ddc < 0 || ddc > 1 || !m_panMoveDiag[ddc].active)
        return;
    PanMoveDiag& d = m_panMoveDiag[ddc];
    const qint64 t = d.clock.elapsed();
    const std::size_t n = bins.size();
    if (first < n && keep >= 16 && first + keep <= n && d.points.size() < 6000) {
        // The view as drawn: 20th percentile, median and maximum of its bins,
        // on the trace's ruler; the published floor; the attenuator; how many
        // of the view's bins are still marked unsettled.
        std::vector<float> v(bins.begin() + static_cast<std::ptrdiff_t>(first),
                             bins.begin() + static_cast<std::ptrdiff_t>(first + keep));
        const std::size_t k20 = v.size() / 5;
        const std::size_t k50 = v.size() / 2;
        std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k20), v.end());
        const float p20 = v[k20];
        std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k50), v.end());
        const float p50 = v[k50];
        const float mx = *std::max_element(v.begin(), v.end());
        const long long uLo = std::max<long long>(unsettledLo, static_cast<long long>(first));
        const long long uHi = std::min<long long>(unsettledHi, static_cast<long long>(first + keep));
        const int unsPct = uHi > uLo ? static_cast<int>(100 * (uHi - uLo) / static_cast<long long>(keep)) : 0;
        ++d.frames;
        d.points += QStringLiteral(" %1:%2/%3/%4,f%5,a%6,u%7")
                        .arg(t)
                        .arg(p20 + dispOff, 0, 'f', 0)
                        .arg(p50 + dispOff, 0, 'f', 0)
                        .arg(mx + dispOff, 0, 'f', 0)
                        .arg(anan::AnanUiState::instance().shownFloorDbm[ddc], 0, 'f', 1)
                        .arg(ananRxAtt(ddc))
                        .arg(unsPct);
    }
    if (t - d.lastMoveMs < 3000)
        return;
    const Receiver* r = rx(ddc);
    qCInfo(lcHl2).noquote().nospace()
        << "ANAN pan move RX" << ddc + 1 << ": " << d.moves << " NCO moves, " << QString::number(d.totalHz, 'f', 0)
        << " Hz in all, over " << d.lastMoveMs << " ms; before: floor " << QString::number(d.floorBefore, 'f', 1)
        << " dBm, ATT " << d.attBefore << " dB; FFT " << n << ", view " << keep << " bins from " << first
        << ", average step " << (r ? r->panAverage : -1) << (r && r->panWeightedAverage ? " (log)" : "")
        << ", AUTO ATT " << (m_ananAutoOn[ddc] ? "on" : "off") << "; " << d.frames
        << " frames (ms:p20/median/max of the view dBm, f published floor, a ATT, u % of the view unsettled):"
        << d.points;
    d.active = false;
}

void Hl2Backend::settlePanViews()
{
    // After a drag: a view left in the DDC filter's roll-off (beyond the
    // clean 80 %) is brought back in by the smallest NCO move that fits it.
    const double rate = panRateHz();
    for (const auto& ids : m_ids.all()) {
        Receiver* r = rx(ids.ddcIndex);
        if (!r)
            continue;
        const double off = viewOffsetHz(*r);
        const double slack = std::max(0.0, (rate * anan::usableSpanFraction() - panViewHz(*r)) / 2.0);
        if (std::abs(off) <= slack + 1.0)
            continue;
        const double center = panCenterHz(*r);
        moveNcoForView(ids.ddcIndex, *r, center - std::copysign(slack, off), center);
        emitPanState(ids.ddcIndex);
    }
}

void Hl2Backend::setPanBandwidth(const QString& panId, double hz)
{
    ananUnkeyEvent(QStringLiteral("setPanBandwidth %1 Hz").arg(hz, 0, 'f', 0));
    // ANAN-100D port (operator, 30.10): a pan bandwidth request is a DISPLAY
    // ZOOM inside the current DDC rate -- drag on the frequency scale. The rate
    // is changed only by the rate buttons (extension verb "anan.rate"), so the
    // zoom no longer snaps to 48/96/192/384 kHz.
    if (!(hz > 0.0))
        return;
    const int ddc = ddcForPan(panId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    // MicronSDR branch, build 925: a continuous zoom over every band scope
    // width -- the view decides the band scope's rate (micronFitScope), the
    // sound goes on.
    if (m_micron.load(std::memory_order_relaxed)) {
        const double maxView = static_cast<double>(micron::MicronUsb::bs0SpanHz(5)) * anan::usableSpanFraction();
        micronFitScope(ddc, *r, std::clamp(hz, ananMinViewHz(), maxView));
        emitPanState(ddc);
        return;
    }
    const double rate = panRateHz();
    const double minView = ananMinViewHz();
    const double maxView = rate * anan::kUsableSpanFraction;
    const double view = std::clamp(hz, minView, maxView);
    const double next = view >= maxView * 0.999 ? 0.0 : view;
    if (next != r->zoomViewHz) {
        r->zoomViewHz = next;
        // Build 364: the centre of this step was applied (setPanCenter, just
        // before) against the OLD width. If the wider view no longer fits the
        // band the DDC captures, centre the NCO on it now -- once -- rather
        // than show a view the spectrum cannot fill until the next step.
        {
            constexpr double kCaptureReach = 0.96;   // setPanCenter's kDragReach
            const double reach = std::max(0.0, (rate * kCaptureReach - panViewHz(*r)) / 2.0);
            if (std::abs(viewOffsetHz(*r)) > reach) {
                const double centre = panCenterHz(*r);
                moveNcoForView(ddc, *r, centre, centre);
            }
        }
        // Not dropped and not rebuilt per drag step (that restarted the
        // trace): the FFT is unchanged by a crop, and its size follows the
        // zoom once the gesture has settled.
        if (!m_zoomFftTimer) {
            m_zoomFftTimer = new QTimer(this);
            m_zoomFftTimer->setSingleShot(true);
            m_zoomFftTimer->setInterval(400);
            connect(m_zoomFftTimer, &QTimer::timeout, this, [this] {
                for (Receiver& rcv : m_rx)
                    applyZoomFftSize(rcv);
            });
        }
        m_zoomFftTimer->start();
    }
    emitPanState(ddc);
}

// Build 226: the narrowest display zoom (1.5 kHz, or rate / 64), reported to
// the widget as the pan's lower bandwidth limit so it stops there instead of
// asking for less and being pulled back (the "jerking" at full zoom).
double Hl2Backend::ananMinViewHz() const
{
    return std::max(1500.0, static_cast<double>(m_sampleRateHz) / 64.0);
}

int Hl2Backend::widestRateForReceiversHz() const
{
    if (m_micron.load(std::memory_order_relaxed))
        return micron::MicronUsb::bs0SpanHz(5);   // MicronSDR branch, build 925
    // Pan zoom limits = the DDC rates this radio can run; nothing above the
    // seam can derive them (the FlexLib model table would allow 5.4 MHz). The
    // upper limit falls as receivers are added because span and receiver count
    // share the 100BASE-T budget, matching what applyPanBandwidth() accepts.
    const int running = m_ids.empty() ? 1 : m_ids.size();
    int widestHz = kIqSampleRatesHz[0];
    for (const int r : iqRates()) {
        if (r <= maxIqRateHz() && ananReceiversAtRate(r, running) >= running)
            widestHz = std::max(widestHz, r);
    }
    return widestHz;
}

double Hl2Backend::panViewHz(const Receiver& r) const
{
    // The widest view is the usable 80 % of the rate (kUsableSpanFraction):
    // the spectrum lambda crops to this, so the DDC filter's edges never
    // reach the panadapter, the waterfall or the AUTO attenuator.
    const double full = panRateHz() * anan::usableSpanFraction();
    return (r.zoomViewHz > 0.0 && r.zoomViewHz < full) ? r.zoomViewHz : full;
}

// ── MicronSDR branch, build 925: the panorama from the band scope (BS0) ──

double Hl2Backend::panRateHz() const noexcept
{
    // The band the pan's view moves in: the DDC rate on the ANAN, the band
    // scope's width on the Micron-TRX (its receiver is 48 kHz whatever the
    // panorama shows).
    if (m_micron.load(std::memory_order_relaxed))
        return static_cast<double>(micron::MicronUsb::bs0SpanHz(m_micronScopeRate));
    return static_cast<double>(m_sampleRateHz);
}

void Hl2Backend::micronFitScope(int ddc, Receiver& r, double viewHz)
{
    // MicronSDR's SdrPlugin::setPanoramaView: the narrowest band scope the
    // view takes at most the usable 90 % of, and down again below 44 % (after
    // a step down the view takes 88 %): ~1 band scope bin per pixel at every
    // zoom, and no rate flapping at a boundary.
    int rate = m_micronScopeRate;
    const auto span = [](int code) { return static_cast<double>(micron::MicronUsb::bs0SpanHz(code)); };
    while (rate < micron::MicronUsb::BS0_RATES - 1 && viewHz > anan::usableSpanFraction() * span(rate))
        ++rate;
    while (rate > 0 && viewHz < 0.44 * span(rate))
        --rate;
    if (rate != m_micronScopeRate) {
        qCInfo(lcHl2) << "Micron-TRX: band scope" << span(rate) / 1000.0 << "kHz for a view of"
                      << std::lround(viewHz) << "Hz";
        m_micronScopeRate = rate;
    }
    // Build 932: the panadapter's corner shows the band scope's width.
    anan::AnanUiState::instance().micronScopeHz = micron::MicronUsb::bs0SpanHz(rate);
    const double full = span(rate) * anan::usableSpanFraction();
    r.zoomViewHz = viewHz >= full * 0.999 ? 0.0 : viewHz;
    // The view must lie inside the band scope (setPanBandwidth's reach): if
    // not, the band scope is centred on the view, once.
    const double reach = std::max(0.0, (span(rate) - panViewHz(r)) / 2.0);   // build 929: to the edges
    if (std::abs(viewOffsetHz(r)) > reach) {
        const double centre = panCenterHz(r);
        moveNcoForView(ddc, r, centre, centre);
    }
    pushMicronScope(r);
}

void Hl2Backend::pushMicronScope(const Receiver& r)
{
    if (!m_micron.load(std::memory_order_relaxed) || m_rx.empty() || &r != &m_rx[0] || !m_metis)
        return;
    const std::uint32_t hz = ncoCommandHz(r.ncoHz);
    if (hz == m_micronScopeSentHz && m_micronScopeRate == m_micronScopeSentRate)
        return;
    m_micronScopeSentHz = hz;
    m_micronScopeSentRate = m_micronScopeRate;
    m_micronScopeSentTrueHz = r.ncoHz;
    QMetaObject::invokeMethod(m_metis, "setMicronScope", Qt::QueuedConnection,
                              Q_ARG(std::uint32_t, hz), Q_ARG(int, m_micronScopeRate));
}

// Build 930 (operator, 30.11: "while zooming the panorama jerks, fills in
// late and its redrawing is seen -- in MicronSDR it is absolutely smooth; look
// how the panorama is done there and do the same"). MicronSDR's Panarama keeps
// the band scope in ABSOLUTE frequencies and composes the picture for the view
// at every redraw: zooming or dragging only resamples what is there, at once,
// and nothing waits for a new frame. The same here (the widget takes frames
// made for its view, so the backend composes one at every view change):
//   - every frame updates the smoothed spectrum (the operator's FFT AVG) in
//     the frame's own frequencies; a new centre or band scope rate moves /
//     resamples the smoothed bins (the max of the bins they cover), it does
//     not restart them (Panarama::smoothDeviceFrame);
//   - the newest frame of every rate is kept (devCache): where the current
//     frame does not reach (zooming out before the wider band scope's first
//     frame), the view is filled from them, else from the noise floor -- no
//     empty edges (Panarama::composeView);
//   - a screen point is the MAXIMUM of the bins it touches: a narrow carrier
//     is never lost, zoomed in a bin is a step (Panarama::sampleFrame);
//   - every view change (zoom step, drag) composes and publishes the picture
//     at once (emitPanState), with no waterfall row; the waterfall takes the
//     frames themselves, a row per frame period.
double Hl2Backend::micronDispOffDb(int rate, double spanHz) const
{
    // dBm as the ANAN's panadapter: the power in 500 Hz on the S-meter's
    // reference. The bins are in the FPGA scale (protocol 3.2: true dBFS =
    // value + 3 * rate), window BH4 with an ENBW of 2 bins; the ANAN's
    // spectrum reads a tone kToneGainDb above its dBFS, the same here.
    const double binHz = spanHz / micron::MicronUsb::BS0_BINS;
    return 3.0 * rate + Hl2Spectrum::kToneGainDb + 10.0 * std::log10(500.0 / (2.0 * binHz))
         + m_dbRef.offsetDb() + ananDisplayCalDb() - ananXvtrRxGainDb(0);
}

namespace {
// The maximum of the bins [fa, fb] touches in a frame (bin j centred on
// centre + (j - 2048) * bin width); false when the point's centre is outside.
bool micronSampleMax(const std::vector<float>& db, double centerHz, double spanHz,
                     double fa, double fb, float* val)
{
    const int n = static_cast<int>(db.size());
    if (n <= 0 || !(spanHz > 0.0))
        return false;
    const double binw = spanHz / n;
    const double ja = (fa - centerHz) / binw + n / 2 + 0.5;
    const double jb = (fb - centerHz) / binw + n / 2 + 0.5;
    const double jc = (ja + jb) / 2.0;
    if (jc < 0.0 || jc >= n)
        return false;
    // (build 931: a hair inside, so a point laid exactly on a bin -- the wide
    // trace's grid -- does not take a neighbour by a rounding error)
    const int i0 = std::clamp(static_cast<int>(std::floor(ja + 1e-6)), 0, n - 1);
    int i1 = std::clamp(static_cast<int>(std::ceil(jb - 1e-6)) - 1, 0, n - 1);
    if (i1 < i0)
        i1 = i0;
    float m = db[static_cast<std::size_t>(i0)];
    for (int i = i0 + 1; i <= i1; ++i)
        m = std::max(m, db[static_cast<std::size_t>(i)]);
    *val = m;
    return true;
}

// Build 981 (from micronPublishFloor, build 931): MicronSDR's floor of the
// visible band [f0, f1] in a band scope frame -- the 20th percentile of its
// bins, at least 1024 bins around the band's middle. false: no frame.
bool micronBandP20(const std::vector<float>& db, double centerHz, double spanHz,
                   double f0, double f1, float* val)
{
    const int n = static_cast<int>(db.size());
    if (n < 16 || !(spanHz > 0.0))
        return false;
    const double bw = spanHz / n;
    int j0 = static_cast<int>(std::floor((f0 - centerHz) / bw)) + n / 2;
    int j1 = static_cast<int>(std::ceil((f1 - centerHz) / bw)) + n / 2 - 1;
    const int minStatBins = std::min(1024, n);
    if (j1 - j0 + 1 < minStatBins) {
        const int c = (j0 + j1) / 2;
        j0 = c - minStatBins / 2;
        j1 = j0 + minStatBins - 1;
    }
    j0 = std::clamp(j0, 0, n - 1);
    j1 = std::clamp(j1, j0, n - 1);
    std::vector<float> v(db.begin() + j0, db.begin() + j1 + 1);
    const std::size_t m = v.size();
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(m / 5), v.end());
    if (!std::isfinite(v[m / 5]))
        return false;
    *val = v[m / 5];
    return true;
}
} // namespace

void Hl2Backend::micronCompose(double f0, double f1, std::size_t points, std::vector<float>& out) const
{
    out.resize(points);
    if (points == 0)
        return;
    const double w = (f1 - f0) / static_cast<double>(points);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (std::size_t i = 0; i < points; ++i) {
        const double fa = f0 + static_cast<double>(i) * w;
        const double fb = fa + w;
        float v = 0.0f;
        if (m_micronSm.valid && micronSampleMax(m_micronSm.db, m_micronSm.centerHz, m_micronSm.spanHz, fa, fb, &v)) {
            out[i] = v;
            continue;
        }
        bool done = false;
        for (int rr = 0; rr < micron::MicronUsb::BS0_RATES && !done; ++rr) {
            const MicronFrame& c = m_micronCache[rr];
            if (!c.valid || rr == m_micronSm.rate || now - c.timeMs > 5000)
                continue;   // MicronSDR: DEV_CACHE_MAX_AGE_MS
            if (micronSampleMax(c.db, c.centerHz, c.spanHz, fa, fb, &v)) {
                out[i] = v;
                done = true;
            }
        }
        if (!done)
            out[i] = m_micronNoiseDb;
    }
}

// Build 992: the ANAN / HL2 waterfall rows' noise model (MicronSDR
// Panarama::onDeviceFrame): p10 and p30 of the row; for exponential noise
// p30 - p10 is 5.3 dB, so spread = (p30 - p10) / 5.3 (a row bin averaging
// several FFT bins scatters less) and the mean = p30 + 4.48 x spread.
void Hl2Backend::wfNoiseUpdate(int slot, const std::vector<float>& row)
{
    if (slot < 0 || slot > 3 || row.size() < 64)
        return;
    m_wfNoiseScratch.assign(row.begin(), row.end());
    const std::size_t n = m_wfNoiseScratch.size();
    std::nth_element(m_wfNoiseScratch.begin(),
                     m_wfNoiseScratch.begin() + static_cast<std::ptrdiff_t>(n / 10),
                     m_wfNoiseScratch.end());
    const float p10 = m_wfNoiseScratch[n / 10];
    std::nth_element(m_wfNoiseScratch.begin(),
                     m_wfNoiseScratch.begin() + static_cast<std::ptrdiff_t>(n * 3 / 10),
                     m_wfNoiseScratch.end());
    const float p30 = m_wfNoiseScratch[n * 3 / 10];
    if (!std::isfinite(p10) || !std::isfinite(p30))
        return;
    const float spread = std::clamp((p30 - p10) / 5.3f, 0.2f, 2.0f);
    const float mean = p30 + 4.48f * spread;
    if (!m_wfNoiseOk[slot]) {
        m_wfNoiseMeanDb[slot] = mean;
        m_wfNoiseSpread[slot] = spread;
        m_wfNoiseOk[slot] = true;
    } else {
        m_wfNoiseMeanDb[slot] += 0.1f * (mean - m_wfNoiseMeanDb[slot]);
        m_wfNoiseSpread[slot] += 0.1f * (spread - m_wfNoiseSpread[slot]);
    }
}

float Hl2Backend::wfNoiseSample(int slot)
{
    std::uint32_t r = m_micronNoiseRand;
    r ^= r << 13;
    r ^= r >> 17;
    r ^= r << 5;
    m_micronNoiseRand = r;
    const double u = (static_cast<double>(r) + 0.5) / 4294967296.0;
    const int s = std::clamp(slot, 0, 3);
    return m_wfNoiseMeanDb[s] + m_wfNoiseSpread[s] * static_cast<float>(10.0 * std::log10(-std::log(u)));
}

// Build 988 (MicronSDR Panarama::noiseSample): one point of synthetic
// receiver noise -- exponential power around the measured mean noise
// (m_micronNoiseDb, "p30 + 4.48 dB" of each frame), so a waterfall area the
// device sent nothing for looks like the band's own noise, not a black field.
float Hl2Backend::micronNoiseSample()
{
    std::uint32_t r = m_micronNoiseRand;
    r ^= r << 13;
    r ^= r >> 17;
    r ^= r << 5;
    m_micronNoiseRand = r;
    const double u = (static_cast<double>(r) + 0.5) / 4294967296.0;
    return m_micronNoiseDb + static_cast<float>(10.0 * std::log10(-std::log(u)));
}

void Hl2Backend::micronPublishView(bool withRow)
{
    if (!m_micron.load(std::memory_order_relaxed) || m_rx.empty() || !m_micronSm.valid)
        return;
    const Receiver& r = m_rx[0];
    const auto* ids = m_ids.byDdc(0);
    if (!ids || !r.dsp)
        return;
    const double vC = panCenterHz(r);
    const double vW = panViewHz(r);
    std::vector<float> out;
    micronCompose(vC - vW / 2.0, vC + vW / 2.0, 4096, out);
    micronPublishFloor(vC - vW / 2.0, vC + vW / 2.0);
    // Build 1018: the ruler options of Appearance > Panadapter, on what goes
    // out only (the frames, the floor and the AUTO attenuator stay on the
    // noise-true ruler). A point is the maximum of the band scope bins it
    // touches: the noise bandwidth of a BH4 bin, 2 bins.
    const double rulerDb = ananPanRulerDb(0, 2.0 * m_micronSm.spanHz / micron::MicronUsb::BS0_BINS, vW);
    const auto applyRuler = [rulerDb](std::vector<float>& v) {
        if (rulerDb == 0.0)
            return;
        for (float& x : v)
            x += static_cast<float>(rulerDb);
    };
    applyRuler(out);
    SpectrumCoverage wf;
    if (withRow && m_micronAccN > 0 && m_micronAcc.size() == static_cast<std::size_t>(micron::MicronUsb::BS0_BINS)) {
        // The waterfall row: the power mean of the frames since the last row,
        // the whole band scope with its true RF bounds.
        const int n = micron::MicronUsb::BS0_BINS;
        std::vector<float> row(static_cast<std::size_t>(n));
        for (int j = 0; j < n; ++j)
            row[static_cast<std::size_t>(j)] = static_cast<float>(
                10.0 * std::log10(m_micronAcc[static_cast<std::size_t>(j)] / m_micronAccN + 1e-30));
        const double binHz = m_micronAccSpanHz / n;
        const double lowHz = m_micronAccCenterHz - (n / 2) * binHz;
        // Build 988 (operator, 05.12: "the waterfall is not drawn beyond the
        // screen over the whole possible width -- black fields when moving;
        // look how MicronSDR does it, it was solved there long ago").
        // MicronSDR's Panarama::writeWaterfallFrameLines: a waterfall line is
        // made for a range wider than the screen around its centre, composed
        // (composeView) from the frame where it has data, else from the newest
        // frame of another band scope rate (5 s at most), else synthetic noise
        // with the measured statistics -- every line full, no black areas
        // after a drag or a zoom-out. Here: the band scope (the frames' mean)
        // and the view's centre +-2 views (1.5 views beyond each edge), one
        // point per band scope bin (16384 at most), in absolute frequencies.
        const double binw = binHz;
        double lo = std::min(vC - 2.0 * vW, lowHz);
        double hi = std::max(vC + 2.0 * vW, lowHz + n * binHz);
        lo = std::max(lo, 1.0);
        std::vector<float> wide;
        if (binw > 0.0 && hi > lo) {
            // On the band scope's bin grid (bin j centred on centre +
            // (j - n/2) * binw: its edges half a bin off), so its own bins
            // come out unchanged -- as the wide panorama trace (build 931).
            const double edge0 = m_micronAccCenterHz - (n / 2 + 0.5) * binw;
            double f0 = edge0 + std::floor((lo - edge0) / binw) * binw;
            double f1 = edge0 + std::ceil((hi - edge0) / binw) * binw;
            if (f0 < 1.0)
                f0 += binw;
            std::size_t points = static_cast<std::size_t>(std::llround((f1 - f0) / binw));
            constexpr std::size_t kMaxRowPoints = 16384;
            if (points > kMaxRowPoints) {
                f0 = lo;
                f1 = hi;
                points = kMaxRowPoints;
            }
            if (points >= 2 && f1 > f0) {
                wide.resize(points);
                const double w = (f1 - f0) / static_cast<double>(points);
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                // Build 989 (MicronSDR's WF_STRIP): the left 5 % of the row is
                // synthetic noise whatever is there -- the panadapter repeats it
                // where no row reaches (a zoom-out past the rows' width).
                const std::size_t strip = static_cast<std::size_t>(
                    std::llround(anan::kMicronWfNoiseStripFrac * static_cast<double>(points)));
                for (std::size_t i = 0; i < points; ++i) {
                    if (i < strip) {
                        wide[i] = micronNoiseSample();
                        continue;
                    }
                    const double fa = f0 + static_cast<double>(i) * w;
                    const double fb = fa + w;
                    float v = 0.0f;
                    if (micronSampleMax(row, m_micronAccCenterHz, m_micronAccSpanHz, fa, fb, &v)) {
                        wide[i] = v;
                        continue;
                    }
                    bool done = false;
                    for (int rr = 0; rr < micron::MicronUsb::BS0_RATES && !done; ++rr) {
                        const MicronFrame& c = m_micronCache[rr];
                        if (!c.valid || rr == m_micronSm.rate || now - c.timeMs > 5000)
                            continue;   // MicronSDR: DEV_CACHE_MAX_AGE_MS
                        if (micronSampleMax(c.db, c.centerHz, c.spanHz, fa, fb, &v)) {
                            wide[i] = v;
                            done = true;
                        }
                    }
                    if (!done)
                        wide[i] = micronNoiseSample();
                }
                applyRuler(wide);
                wf.bins = floatBytes(wide);
                wf.lowMhz = f0 / 1.0e6;
                wf.highMhz = f1 / 1.0e6;
            }
        }
        if (wide.empty()) {   // no wider range: the band scope as before
            applyRuler(row);
            wf.bins = floatBytes(row);
            wf.lowMhz = lowHz / 1.0e6;
            wf.highMhz = (lowHz + n * binHz) / 1.0e6;
        }
        if (!wf.valid())
            wf = SpectrumCoverage();
        std::fill(m_micronAcc.begin(), m_micronAcc.end(), 0.0);
        m_micronAccN = 0;
    }
    if (!withRow)
        wf.noRow = true;   // a view change: the picture only, no waterfall row
    // Build 931 (operator, 30.11: "dragging the panorama, the bins coming
    // into the screen, already filled, still come in distorted -- can we draw
    // them in advance over the whole available width?"). The same picture
    // over everything the band scope holds around the view: the widget fills
    // a drag / zoom step from it at once, as MicronSDR composes every redraw.
    {
        const MicronFrame& sm = m_micronSm;
        const int n = micron::MicronUsb::BS0_BINS;
        const double binw = sm.spanHz / n;
        double lo = std::min(vC - vW / 2.0, sm.centerHz - sm.spanHz / 2.0);
        double hi = std::max(vC + vW / 2.0, sm.centerHz + sm.spanHz / 2.0);
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (int rr = 0; rr < micron::MicronUsb::BS0_RATES; ++rr) {
            const MicronFrame& c = m_micronCache[rr];
            if (!c.valid || rr == sm.rate || now - c.timeMs > 5000)
                continue;
            lo = std::min(lo, c.centerHz - c.spanHz / 2.0);
            hi = std::max(hi, c.centerHz + c.spanHz / 2.0);
        }
        // At most 1.5 x the wider of the view and the band scope each side:
        // a drag goes no further before the next picture.
        const double reach = 1.5 * std::max(vW, sm.spanHz);
        lo = std::max({lo, vC - reach, 1.0});
        hi = std::min(hi, vC + reach);
        if (binw > 0.0 && hi > lo) {
            // The points on the smoothed band scope's bins (bin j centred on
            // centre + (j - n/2) * binw): one bin per point inside it.
            const double edge0 = sm.centerHz - (n / 2 + 0.5) * binw;
            double f0 = edge0 + std::floor((lo - edge0) / binw) * binw;
            double f1 = edge0 + std::ceil((hi - edge0) / binw) * binw;
            std::size_t points = static_cast<std::size_t>(std::llround((f1 - f0) / binw));
            constexpr std::size_t kMaxPoints = 16384;
            if (points > kMaxPoints) {
                f0 = lo;
                f1 = hi;
                points = kMaxPoints;
            }
            if (points >= 2 && f0 > 0.0) {
                std::vector<float> wide;
                micronCompose(f0, f1, points, wide);
                applyRuler(wide);
                wf.trace = floatBytes(wide);
                wf.traceLowMhz = f0 / 1.0e6;
                wf.traceHighMhz = f1 / 1.0e6;
            }
        }
    }
    emit spectrumFrameReady(ids->uiNumber, floatBytes(out), wf);
}

void Hl2Backend::micronPublishFloor(double f0, double f1)
{
    // MicronSDR (Panarama::applyDeviceFrame, the floor for its automatics):
    // the 20th percentile of the smoothed band scope bins over the visible
    // band, at least 1024 bins around its middle -- not from the drawn trace,
    // whose points are maxima of bins and whose edges a drag brings in.
    const MicronFrame& sm = m_micronSm;
    const int n = micron::MicronUsb::BS0_BINS;
    if (!sm.valid || sm.db.size() != static_cast<std::size_t>(n) || !(sm.spanHz > 0.0))
        return;
    float floorDbm = 0.0f;
    if (!micronBandP20(sm.db, sm.centerHz, sm.spanHz, f0, f1, &floorDbm))
        return;
    auto& ui = anan::AnanUiState::instance();
    ui.micronFloorDbm[0] = floorDbm;
    ui.micronFloorAtMs[0] = QDateTime::currentMSecsSinceEpoch();
    micronNoiseLineStep(static_cast<double>(floorDbm));   // build 981
}

// ANAN fork build 1042 (operator, 11.12: "the noise line in 500 Hz must stand
// still and wait for the unfreeze; instead it drops and then comes back").
// After an over the receive data still carries it for a while (the
// receivers hear the transmitter 178-285 ms after the unkey, the spectrum's
// average and the band scope's smoothing hold the over's frames longer), and
// the line followed that at once: down, then back. Now the line -- and with
// it Auto AGC and the AGC gate, which follow it -- keeps the value it had
// before the over until the floor measured after it is back within
// kNoiseLineBackDb of that value for kNoiseLineBackMs, at least
// kNoiseLineGuardMs after the first value after the over. A floor that
// really changed meanwhile (an antenna, a band) is taken once it has held a
// level of its own for kNoiseLineNewLevelMs; kNoiseLineCapMs at most.
bool Hl2Backend::noiseLineHeldAfterOver(int rx, double nowDb)
{
    constexpr qint64 kNoiseLineGuardMs = 350;      // as kAnanUnkeyGuardMs
    constexpr double kNoiseLineBackDb = 3.0;
    constexpr qint64 kNoiseLineBackMs = 150;
    constexpr double kNoiseLineStableDb = 1.5;
    constexpr qint64 kNoiseLineNewLevelMs = 1000;
    constexpr qint64 kNoiseLineCapMs = 3000;
    if (rx < 0 || rx > 3)
        return false;
    NoiseLineHold& h = m_noiseLineHold[rx];
    if (!h.active)
        return false;
    if (!m_ananShownFloorOk[rx]) {   // nothing to hold yet
        h = NoiseLineHold{};
        return false;
    }
    const qint64 t = QDateTime::currentMSecsSinceEpoch();
    if (h.sinceMs == 0) {
        h.sinceMs = t;
        h.inBandSinceMs = 0;
        h.stableSinceMs = t;
        h.stableRefDb = nowDb;
        h.minDb = nowDb;
        h.maxDb = nowDb;
        h.values = 0;
    }
    ++h.values;
    h.minDb = std::min(h.minDb, nowDb);
    h.maxDb = std::max(h.maxDb, nowDb);
    const double held = m_ananShownFloor[rx];
    if (std::abs(nowDb - held) <= kNoiseLineBackDb) {
        if (h.inBandSinceMs == 0)
            h.inBandSinceMs = t;
    } else {
        h.inBandSinceMs = 0;
    }
    if (std::abs(nowDb - h.stableRefDb) > kNoiseLineStableDb) {
        h.stableRefDb = nowDb;
        h.stableSinceMs = t;
    }
    const qint64 age = t - h.sinceMs;
    const bool back = age >= kNoiseLineGuardMs && h.inBandSinceMs > 0
                      && t - h.inBandSinceMs >= kNoiseLineBackMs;
    const bool newLevel = age >= kNoiseLineGuardMs && t - h.stableSinceMs >= kNoiseLineNewLevelMs;
    if (!back && !newLevel && age < kNoiseLineCapMs) {
        // Held, not stale: the line stays drawn (it hides 3 s after its last
        // value) at the value from before the over -- build 1044: put back
        // at once if the over (DUP) showed its own.
        auto& ui = anan::AnanUiState::instance();
        ui.shownFloorDbm[rx] = held + ananDisplayCalDb() - ananXvtrRxGainDb(rx);
        ui.shownFloorAtMs[rx] = t;
        return true;
    }
    qCInfo(lcHl2).noquote()
        << QStringLiteral("ANAN noise line RX%1: held %2 ms after the over (%3 values, %4 .. %5 dB "
                          "against the line), %6")
               .arg(rx + 1)
               .arg(age)
               .arg(h.values)
               .arg(h.minDb - held, 0, 'f', 1)
               .arg(h.maxDb - held, 0, 'f', 1)
               .arg(back ? QStringLiteral("the floor back at the line")
                         : newLevel ? QStringLiteral("a new floor level, %1 dB")
                                          .arg(nowDb - held, 0, 'f', 1)
                                    : QStringLiteral("released at the cap"));
    h = NoiseLineHold{};
    return false;
}

// ANAN fork build 1044 (operator, 11.12, DUP: the receive and the transmit
// states remembered and put in at the change). In DUP the receivers go on
// through the over and hear it; the noise line shows what they hear then --
// its own value, smoothed as the receive one and kept from over to over, so
// the next over starts the line where the last one left it (with the
// spectrum's average, Hl2Spectrum::markOverStart). Display only: Auto AGC,
// the AGC gate and the AUTO attenuator stay on the receive value (the AGC is
// held through the over); after the over the receive value is back at once
// and held (noiseLineHeldAfterOver).
void Hl2Backend::ananNoiseLineOverValue(int rx, double nowDb)
{
    if (rx < 0 || rx > 3 || !std::isfinite(nowDb))
        return;
    double& v = m_ananShownFloorTx[rx];
    v = m_ananShownFloorTxOk[rx] ? 0.8 * v + 0.2 * nowDb : nowDb;
    m_ananShownFloorTxOk[rx] = true;
    auto& ui = anan::AnanUiState::instance();
    ui.shownFloorDbm[rx] = v + ananDisplayCalDb() - ananXvtrRxGainDb(rx);
    ui.shownFloorAtMs[rx] = QDateTime::currentMSecsSinceEpoch();
}

// Build 981: the ANAN's noise line (ananNoiseLineStep, from "the noise floor
// is kept WITHOUT the meter's calibration" on) for the Micron's receiver, on
// the band scope floor -- the same quantity: the 20th percentile of the
// smoothed spectrum over the view, dBm / 500 Hz on the S-meter's reference
// (micronDispOffDb), here with the calibration and the transverter's RX Gain
// in it, which are taken off to get the ANAN's m_ananShownFloor. Then, in
// the ANAN's order: the shown floor, Auto AGC, the AGC gate, the sub
// receiver's AGC, the own-noise capture. Not while transmitting.
void Hl2Backend::micronNoiseLineStep(double floorDispDbm)
{
    constexpr int rx = 0;
    if (m_keyed || m_radioPtt) {
        m_noiseLineHold[rx].active = true;   // build 1042
        m_noiseLineHold[rx].sinceMs = 0;
    }
    if (!m_micron.load(std::memory_order_relaxed) || m_rx.empty() || m_keyed || m_radioPtt
        || !std::isfinite(floorDispDbm))
        return;
    const double calDb = ananDisplayCalDb();
    const double xvtrDb = ananXvtrRxGainDb(rx);
    const double now = floorDispDbm - calDb + xvtrDb;
    if (noiseLineHeldAfterOver(rx, now))   // build 1042
        return;
    m_ananShownFloor[rx] = m_ananShownFloorOk[rx] ? 0.8 * m_ananShownFloor[rx] + 0.2 * now : now;
    m_ananShownFloorOk[rx] = true;
    auto& ui = anan::AnanUiState::instance();
    ui.shownFloorDbm[rx] = m_ananShownFloor[rx] + calDb - xvtrDb;
    ui.ownFloorDbm[rx] = std::numeric_limits<double>::quiet_NaN();
    ui.shownFloorAtMs[rx] = QDateTime::currentMSecsSinceEpoch();

    if (!m_ananOwnClock.isValid())
        m_ananOwnClock.start();
    const qint64 t = m_ananOwnClock.elapsed();
    // After an own-noise measurement switches the ATT, the frames already in
    // flight still carry the old one: the smoothing starts afresh until then.
    if (t < m_ananNoiseRestartUntilMs[rx])
        m_ananShownFloorOk[rx] = false;
    ananAutoAgcStep(rx);
    ananPublishAgcGate(rx);
    ananSubAgcStep(rx);
    ananOwnNoiseCaptureStep(rx, t);

    if (t - m_ananNoiseLogMs[rx] >= 10000) {
        m_ananNoiseLogMs[rx] = t;
        const Receiver* r = this->rx(rx);
        qCInfo(lcHl2).nospace()
            << "Micron noise floor RX1: " << QString::number(ui.shownFloorDbm[rx], 'f', 1)
            << " dBm / 500 Hz (band scope, rate code " << m_micronSm.rate << "); S-meter "
            << QString::number(m_ananSMeterRaw[rx] + ui.sMeterCorrDb, 'f', 1)
            << " dBm calibrated, filter " << (r ? r->filterHighHz - r->filterLowHz : 0)
            << " Hz, ATT " << ananRxAtt(rx) << " dB" << (m_ananAutoOn[rx] ? " (AUTO)" : "")
            << ", Auto AGC " << (ui.agcAuto[rx] ? "on" : "off");
    }
}

// Build 981: the AUTO attenuator's measurement on the Micron -- as the
// ANAN's (ananNoiseLineStep, build 360): THIS frame before any averaging,
// the 20th percentile of the bins over the view (micronBandP20) raised to
// the mean noise per bin (exponential noise: -ln(0.8), 6.49 dB), dBm / 500 Hz
// calibrated at the ADC -- the frame is in display dBm, which holds the
// transverter's RX Gain taken off; it is put back (the ANAN's loop works on
// the level at the ADC). Every band scope frame (25 ms); the loop itself
// (ananAutoAttStep) averages 200 ms windows and skips kAnanAttSettleMs after
// a step. Not during the own-noise capture.
void Hl2Backend::micronAutoAttFrame(const std::vector<float>& db, double centerHz, double spanHz,
                                    double f0, double f1)
{
    constexpr int rx = 0;
    if (!m_ananAutoOn[rx] || m_ananCapture.running || m_keyed || m_radioPtt)
        return;
    float p20 = 0.0f;
    if (!micronBandP20(db, centerHz, spanHz, f0, f1, &p20))
        return;
    static const double kP20ToMeanDb = -10.0 * std::log10(-std::log(0.8));   // 6.49 dB
    if (!m_ananOwnClock.isValid())
        m_ananOwnClock.start();
    ananAutoAttStep(rx, static_cast<double>(p20) + kP20ToMeanDb + ananXvtrRxGainDb(rx),
                    m_ananOwnClock.elapsed());
}

void Hl2Backend::onMicronScopeFrame(const QList<float>& db, double centerHz, double spanHz, int rate)
{
    if (!m_micron.load(std::memory_order_relaxed) || m_rx.empty() || !(spanHz > 0.0))
        return;
    constexpr int kBins = micron::MicronUsb::BS0_BINS;
    if (db.size() != kBins || rate < 0 || rate >= micron::MicronUsb::BS0_RATES)
        return;
    const Receiver& r = m_rx[0];
    const auto* ids = m_ids.byDdc(0);
    if (!ids || !r.dsp)
        return;
    // The frame's centre in true RF: the device's (commanded) frequency
    // carries the frequency calibration; the centre commanded last stands for
    // its true RF, and a frame near it (2048-bin frames are shifted by half a
    // bin) takes the same difference.
    double cHz = centerHz;
    if (m_micronScopeSentHz != 0 && std::abs(centerHz - static_cast<double>(m_micronScopeSentHz)) < spanHz)
        cHz += m_micronScopeSentTrueHz - static_cast<double>(m_micronScopeSentHz);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    // The frame in display dBm.
    const double dispOff = micronDispOffDb(rate, spanHz);
    MicronFrame f;
    f.db.resize(static_cast<std::size_t>(kBins));
    for (int j = 0; j < kBins; ++j)
        f.db[static_cast<std::size_t>(j)] = static_cast<float>(db[j] + dispOff);
    f.centerHz = cHz;
    f.spanHz = spanHz;
    f.rate = rate;
    f.timeMs = now;
    f.valid = true;
    // The noise floor (MicronSDR's noise model: p30 + 4.48 dB of exponential
    // noise) fills what no frame covers; it follows slowly (no flicker).
    {
        std::vector<float> tmp(f.db);
        auto mid = tmp.begin() + kBins * 3 / 10;
        std::nth_element(tmp.begin(), mid, tmp.end());
        const float mean = *mid + 4.48f;
        m_micronNoiseDb = m_micronNoiseDb < -199.0f ? mean : m_micronNoiseDb + 0.1f * (mean - m_micronNoiseDb);
    }
    // Build 981: the AUTO attenuator on this frame, over the view.
    {
        const double vC = panCenterHz(r);
        const double vW = panViewHz(r);
        micronAutoAttFrame(f.db, f.centerHz, f.spanHz, vC - vW / 2.0, vC + vW / 2.0);
    }
    m_micronCache[rate] = f;

    // The waterfall row's frames (power, the whole band scope).
    if (std::abs(cHz - m_micronAccCenterHz) > 0.5 || spanHz != m_micronAccSpanHz
        || m_micronAcc.size() != static_cast<std::size_t>(kBins)) {
        m_micronAcc.assign(static_cast<std::size_t>(kBins), 0.0);
        m_micronAccN = 0;
        m_micronAccCenterHz = cHz;
        m_micronAccSpanHz = spanHz;
    }
    for (int j = 0; j < kBins; ++j)
        m_micronAcc[static_cast<std::size_t>(j)] += std::pow(10.0, 0.1 * static_cast<double>(f.db[static_cast<std::size_t>(j)]));
    ++m_micronAccN;

    // ANAN fork build 1043 (operator, 11.12, build 1042: "now the noise line
    // hangs very long"). The smoothed spectrum took the over's frames in
    // (the receiver hears little while transmitting) and came back from them
    // only at the FFT AVG's pace -- seconds -- and the floor and the noise
    // line with it, which 1042 then held all that time. Now it is kept as it
    // was at key-down and put back kMicronOverGuardMs after the over (the
    // receiver still hears the transmitter 178-285 ms after the unkey); the
    // frames after that go on averaging from there, moved to new
    // frequencies as below if the view moved meanwhile. The trace during the
    // over and its tail is as before.
    {
        constexpr qint64 kMicronOverGuardMs = 350;   // as kAnanUnkeyGuardMs
        if (m_keyed || m_radioPtt) {
            if (!m_micronSmPreOver.valid && m_micronSm.valid) {
                m_micronSmPreOver = m_micronSm;
                // Build 1044: the over goes on from the smoothed band scope
                // the last over ended with (moved to this frame's
                // frequencies below if the view moved).
                if (m_micronSmOver.valid) {
                    m_micronSm = m_micronSmOver;
                    m_micronSm.timeMs = now - 1000 / std::max(1, r.panFps);
                }
            }
            m_micronOverEndMs = 0;
        } else if (m_micronSmPreOver.valid) {
            if (m_micronOverEndMs == 0) {
                m_micronOverEndMs = now;
                m_micronSmOver = m_micronSm;   // build 1044: as the over left it
            }
            if (now - m_micronOverEndMs >= kMicronOverGuardMs) {
                m_micronSm = m_micronSmPreOver;
                // One frame interval back, so this frame is averaged in as a
                // frame, not taken whole for the time the over lasted.
                m_micronSm.timeMs = now - 1000 / std::max(1, r.panFps);
                m_micronSmPreOver = MicronFrame();
                m_micronOverEndMs = 0;
                qCInfo(lcHl2).noquote()
                    << QStringLiteral("Micron: the smoothed band scope from before the over put back, %1 ms after it")
                           .arg(kMicronOverGuardMs);
            }
        }
    }

    // The smoothed spectrum (FFT AVG, as Hl2Spectrum: tau from the setting,
    // alpha = 1 - exp(-dt / tau), power or with the weighted average dB), in
    // the frame's frequencies. Every frame goes in.
    const int tauMs = averageTimeMsForStep(r.panAverage);
    const bool logAvg = r.panWeightedAverage;
    if (tauMs <= 0 || !m_micronSm.valid || logAvg != m_micronAvgLog) {
        m_micronSm = f;
        m_micronAvgLog = logAvg;
    } else {
        if (m_micronSm.centerHz != f.centerHz || m_micronSm.spanHz != f.spanHz) {
            // MicronSDR: the smoothed bins move to the new frame's frequencies
            // (resampled when the rate changed: the max of the old bins each new
            // one covers); bins without old data start from the new frame.
            MicronFrame moved = f;
            const double binNew = f.spanHz / kBins;
            const double binOld = m_micronSm.spanHz / kBins;
            for (int k = 0; k < kBins; ++k) {
                const double fa = f.centerHz + (k - kBins / 2 - 0.5) * binNew;
                const double ja = (fa - m_micronSm.centerHz) / binOld + kBins / 2 + 0.5;
                const double jb = ja + binNew / binOld;
                if (ja < 0.0 || jb > kBins)
                    continue;
                const int i0 = std::clamp(static_cast<int>(std::floor(ja)), 0, kBins - 1);
                const int i1 = std::clamp(static_cast<int>(std::ceil(jb)) - 1, i0, kBins - 1);
                float m = m_micronSm.db[static_cast<std::size_t>(i0)];
                for (int i = i0 + 1; i <= i1; ++i)
                    m = std::max(m, m_micronSm.db[static_cast<std::size_t>(i)]);
                moved.db[static_cast<std::size_t>(k)] = m;
            }
            const qint64 smMs = m_micronSm.timeMs;
            m_micronSm = std::move(moved);
            m_micronSm.timeMs = smMs;   // then averaged with the frame, as below
        }
        {
            const double dt = static_cast<double>(std::max<qint64>(1, now - m_micronSm.timeMs));
            const double alpha = 1.0 - std::exp(-dt / tauMs);
            for (int j = 0; j < kBins; ++j) {
                float& a = m_micronSm.db[static_cast<std::size_t>(j)];
                const float cur = f.db[static_cast<std::size_t>(j)];
                if (logAvg) {
                    a += static_cast<float>(alpha * (cur - a));
                } else {
                    const double pa = std::pow(10.0, 0.1 * a);
                    const double pc = std::pow(10.0, 0.1 * cur);
                    a = static_cast<float>(10.0 * std::log10(pa + alpha * (pc - pa) + 1e-30));
                }
            }
        }
        m_micronSm.rate = f.rate;
        m_micronSm.timeMs = now;
        m_micronSm.valid = true;
    }

    // Published at the pan's frame rate, with a waterfall row.
    const qint64 interval = 1000 / std::max(1, r.panFps);
    if (now - m_micronLastFrameMs < interval)
        return;
    m_micronLastFrameMs = now;
    micronPublishView(true);
}

void Hl2Backend::applyZoomFftSize(Receiver& r)
{
    // Enough bins that the view gets ~4096 of them (build 225, a user: "the
    // frequency resolution is too coarse"; was 1024 bins, 16384 points and a
    // 0.1 s window), up to 65536 points and a window of ~0.35 s. The
    // spectrum's window slides (Hl2Spectrum::setSlidingWindow), so a long
    // window costs time smear, not frame rate.
    if (!r.dsp)
        return;
    const int n = spectrumFftSizeFor(r.zoomViewHz, m_sampleRateHz);
    QMetaObject::invokeMethod(r.dsp, "setSpectrumFftSize", Qt::QueuedConnection,
                              Q_ARG(int, n));
}

// Build 230 (operator: "at start I see the old coarse panadapter for a few
// seconds"): the size every receiver chain is BUILT with, not only what a zoom
// applies later. Config's default 1024 used to stand at connect and after
// every rate change until a zoom gesture (or its 400 ms timer) came along.
int Hl2Backend::spectrumFftSizeFor(double zoomViewHz, int rateHz)
{
    const double rate = static_cast<double>(rateHz);
    if (rate <= 0.0)
        return 1024;
    const double full = rate * anan::kUsableSpanFraction;
    const double view = (zoomViewHz > 0.0 && zoomViewHz < full) ? zoomViewHz : full;
    const double want = 4096.0 * rate / view;
    int n = 1024;
    while (n < want && n < 65536 && n * 2 <= rate * 0.35)
        n *= 2;
    return n;
}

void Hl2Backend::setPanRfGain(const QString& panId, int gainDb)
{
    // RF gain is the AD9866's LNA (0x0a[5:0]) and there is exactly ONE of those
    // behind every DDC, so this control is radio-wide however many panadapters
    // present it. The pan id is validated, not used to select a target, and the
    // echo below goes to EVERY pan — a slider that moved only the pane it was
    // dragged on would leave three others showing a gain the radio is not using.
    if (ddcForPan(panId) < 0)
        return;
    // ANAN-100D port: this pan's receiver, and only if it owns its ADC's
    // attenuator and AUTO is not driving it; otherwise re-echo the truth.
    const int rx = ddcForPan(panId);
    if (rx >= 2 || !ananOwnsAtt(rx) || m_ananAutoOn[rx]) {
        m_ananPanEcho.remove(panId);
        ananPushAttenuators();
        return;
    }
    if (rx == 1) {
        m_ananRx2ManualAtt = std::clamp(-gainDb, 0, ananAttMax());
        m_ananPanEcho.remove(panId);
        ananPushAttenuators();
        return;
    }
    // rx == 0 continues below on the HL2 gain path (band memory included).
    const int clamped = qBound(gainMinDb(), gainDb, gainMaxDb());

    // ONLY the register write is redundant when the value has not moved. The
    // equality check used to return above everything below it, which made an
    // operator who set exactly the value already live invisible to the band
    // memory — and the one value guaranteed to be already live is the one a
    // connect param pinned. 20 m stored at -12, connect with lnaGainDb=20, and
    // the operator still on 20 m deliberately setting 20 ended no pin and
    // recorded no band, so the snapshot kept persisting -12. (#5402 review.)
    const bool moved = (clamped != m_lnaGainDb);
    if (moved) {
        applyLnaGainDb(clamped);
        qCInfo(lcHl2) << "HL2 LNA gain:" << m_lnaGainDb << "dB (requested" << gainDb << ")";
    }

    // The operator's gain belongs to the band they set it on (RFC #4603 PR 3).
    // This is also what ends a session pin: the value is now the operator's
    // own choice for this band, so the band memory is theirs to overwrite.
    // Choosing the value the session was pinned to is still choosing it.
    const bool endedPin = m_lnaSessionPin;
    m_lnaSessionPin = false;
    bool recordedBand = false;
    if (!m_currentBandKey.isEmpty()) {
        const auto stored = m_lnaDbByBand.constFind(m_currentBandKey);
        if (stored == m_lnaDbByBand.constEnd() || *stored != m_lnaGainDb) {
            m_lnaDbByBand.insert(m_currentBandKey, m_lnaGainDb);
            recordedBand = true;
        }
    }
    // A slider that moved nothing, ended no pin and changed no stored entry has
    // nothing to persist; notifying anyway would schedule a debounced store for
    // a no-op. Any of the three actually changing still notifies as before.
    if (moved || endedPin || recordedBand) {
        notifyOperatingStateChanged();
    }
}

void Hl2Backend::applyPanBandwidth(double hz)
{
    ananUnkeyEvent(QStringLiteral("applyPanBandwidth %1 Hz").arg(hz, 0, 'f', 0));
    // MicronSDR branch, build 928: the receiver is 48 kHz whatever; a "rate"
    // (the rate buttons, a memory's rate) is the view of that band scope.
    if (m_micron.load(std::memory_order_relaxed)) {
        if (!m_rx.empty() && hz > 0.0) {
            const double maxView = static_cast<double>(micron::MicronUsb::bs0SpanHz(5)) * anan::usableSpanFraction();
            micronFitScope(0, m_rx[0], std::clamp(hz * anan::usableSpanFraction(), ananMinViewHz(), maxView));
        }
        emitAllPanState();
        return;
    }
    // Widening the window means running the DDC at a higher rate. There is no
    // continuous zoom here: the gateware offers four rates, so the request is
    // snapped to the nearest and the caller is told what it actually got via
    // emitPanState() at the end.
    const int rate = nearestIqRateHz(hz);
    if (rate == m_sampleRateHz) {
        // Still re-publish. A zoom the hardware cannot honour must not leave the
        // display sitting on the operator's requested span — the model deferred
        // to us precisely so the view follows the radio, and re-emitting the
        // unchanged span is how the widget snaps back to what is real.
        //
        // The model's setter is change-gated, so RadioModel force-republishes for
        // a raw-spectrum backend on exactly this path; without that the emit here
        // is swallowed and the widget stays wider than the data. (#4470)
        emitAllPanState();
        return;
    }

    // THE COMMITTED RATE, NOT m_sampleRateHz. This is the rate a failed build
    // must put back, and m_sampleRateHz is not it while another crossing is in
    // flight: that one already moved it optimistically to a rate the register
    // has not been written with. Capturing it here made a failed second
    // crossing "restore" a rate the radio had never been commanded to.
    const int previousRate = m_rateLedger.committed();

    // A WIDER span may not fit the receivers that are running. Both axes cost
    // bandwidth, so zooming out with four receivers open can cross the link
    // budget where the same zoom with one receiver would not. Refusing the zoom
    // is better than taking it and dropping EP6 packets, because dropped packets
    // are a gap in every panadapter at once and nothing says why.
    const int allowed = ananReceiversAtRate(rate, static_cast<int>(m_rx.size()));
    if (allowed < static_cast<int>(m_rx.size())) {
        qCWarning(lcHl2).nospace()
            << "HL2: refusing " << rate / 1000 << " kHz span — "
            << m_rx.size() << " receivers would need "
            << QString::asprintf("%.1f", ep6BitsPerSecond(rate, static_cast<int>(m_rx.size())) / 1e6)
            << " Mbit/s on a 100BASE-T link (max " << allowed
            << " receivers at this span). Close a receiver to zoom out further.";
        emitAllPanState();   // snap the widget back to the span that is real
        return;
    }

    m_sampleRateHz = rate;

    // THE RATE REGISTER IS NOT WRITTEN HERE. It used to be — posted to
    // MetisClient at exactly this point, before a single chain had been
    // rebuilt — and that is the ordering this change exists to undo: the radio
    // switched rate and then every receiver spent the length of the rebuild
    // decimating the new IQ for the old rate. The write now happens on the
    // SUCCESS PATH only, in the same I/O-thread turn that installs the new
    // chains, and a failed rebuild therefore never reaches the radio at all.
    // See the install step below and finishRateChange().

    // Three threads. GUI (here): snapshot every Config, since m_rx is GUI-only.
    // Build (m_dspBuildThread): construct all N new chains while the old set
    // keeps running; N because the DDC rate register is radio-wide. I/O
    // (m_metis): if all N built, swap pointers and write the rate register in
    // one turn. The build stays off the I/O thread because EP2 pacing, EP6
    // ingest and processIqBlock run there, and the gateware watchdog halts the
    // stream if EP2 stops (docs/HERMES.md §20.8). No roll-back is needed: on
    // any failure the register and live chains are untouched. Glitch-free
    // audio across a crossing is unmeasured.
    struct RebuildStep {
        // QPointer: a receiver can close mid-build and tearDownReceivers()
        // deleteLater()s it on the I/O thread, so every null check happens on
        // the I/O thread. The build thread only copies these (atomic refcount)
        // and never checks them; buildChannel() is static and takes a Config.
        QPointer<Hl2RxDsp> dsp;
        Hl2RxDsp::Config next;
        std::size_t index = 0;
    };
    std::vector<RebuildStep> steps;
    steps.reserve(m_rx.size());
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        Receiver& r = m_rx[i];
        if (!r.dsp)
            continue;
        RebuildStep st;
        st.dsp = r.dsp;
        st.index = i;
        st.next.inputSampleRateHz = m_sampleRateHz;
        st.next.fftSize = spectrumFftSizeFor(r.zoomViewHz, m_sampleRateHz);   // build 230
        st.next.audioSampleRateHz = 24000;   // AudioEngine's native RX rate
        st.next.mode = modeFromString(r.mode);
        std::tie(st.next.filterLowHz, st.next.filterHighHz) = dspFilterHz(r);
        // Carried through the rebuild rather than reapplied afterwards. A
        // reconfigured channel opens on Config's defaults, so an operator who
        // had moved their AGC would have had it silently snap back to
        // medium/39 dB every time they zoomed.
        st.next.agcMode = wdspAgcMode(r.agcMode);
        st.next.maximumAgcGainDb = agcCeilingFor(r);
        steps.push_back(st);
    }

    // A SECOND CROSSING WHILE ONE IS IN FLIGHT. An operator dragging a zoom
    // produces these back to back. The generation is checked TWICE: once on
    // the I/O thread immediately before anything live is touched, so a
    // superseded set is destroyed instead of installed, and again on the GUI
    // thread so a superseded outcome publishes nothing.
    const quint64 generation = m_rateLedger.beginCrossing();
    const int targetRate = m_sampleRateHz;

    if (steps.empty()) {
        // No chains to rebuild, so nothing can fail — command the rate and
        // publish, which is what the whole success path below reduces to here.
        if (m_metis) {
            QMetaObject::invokeMethod(m_metis, "setSampleRate", Qt::QueuedConnection,
                Q_ARG(AetherSDR::hl2::SampleRate, sampleRateEnum(rate)));
            // Commanded, so it is committed. Queued rather than direct, but
            // nothing can overtake it: the next crossing's register write is
            // posted to the same thread behind this one.
            m_rateLedger.commit(rate);
        }
        Hl2Settings::setSpanMhz(static_cast<double>(m_sampleRateHz) / 1.0e6);
        announceReceiverCeilingRevision();
        emitAllPanState();
        notifyOperatingStateChanged();
        return;
    }

    // m_metis is the handle onto the I/O thread's event loop — the object that
    // actually lives there (publishIoDspList() says the same). It is created in
    // the constructor and deleted in the destructor, after both threads are
    // joined, so it is stable for this object's whole life and safe to capture.
    MetisClient* const metis = m_metis;
    if (!metis) {
        // No wire object means no I/O thread loop to post to and no radio to
        // command. Nothing was changed; report the failure the way a failed
        // build would.
        finishRateChange(false, generation, targetRate, previousRate, {}, 0,
                         "HL2: no wire client to command the new rate");
        return;
    }

    QMetaObject::invokeMethod(metis, [this, metis, steps, generation, targetRate,
                                      previousRate] {
        // I/O thread, turn 1. beginRebuild() first, so control calls arriving
        // during the build update the chain's mirrors instead of blocking on
        // WDSP's setup mutex; installRebuiltChannel() re-applies them at the
        // swap. The NB triple is snapshotted because the channel opens with it
        // and it is not part of Config.
        struct BuildInput {
            Hl2RxDsp::Config cfg;
            WdspChannel::NoiseBlanker nbKind = WdspChannel::NoiseBlanker::Off;
            int nbLevel = 50;
            WdspChannel::NoiseBlankerFill nbFill = WdspChannel::NoiseBlankerFill::Zero;
        };
        std::vector<BuildInput> inputs;
        inputs.reserve(steps.size());
        for (const RebuildStep& st : steps) {
            BuildInput in;
            in.cfg = st.next;
            if (st.dsp) {
                st.dsp->beginRebuild(st.next);
                in.nbKind = st.dsp->noiseBlankerKind();
                in.nbLevel = st.dsp->noiseBlankerLevel();
                in.nbFill = st.dsp->noiseBlankerFill();
            }
            inputs.push_back(in);
        }

        QMetaObject::invokeMethod(m_dspBuildContext, [this, metis, steps, inputs,
                                                      generation, targetRate,
                                                      previousRate] {
            // ---- BUILD THREAD: the whole cost, and nothing live in reach ----
            //
            // SERIAL, and not as a concession: WDSP's OpenChannel and
            // Hl2Spectrum's FFT plan both run under the SAME process-wide lock
            // (WdspChannel.cpp's g_setupMutex, taken by open() and by
            // WdspChannel::fftwSetupLock() which Hl2Spectrum's constructor
            // uses). N builds on N threads would serialise on that lock anyway
            // and the wall clock would be identical. What matters is WHICH
            // thread pays it, not how many.
            std::vector<Hl2RxDsp::RebuildResult> built;
            built.reserve(steps.size());
            bool ok = true;
            std::size_t failedAt = 0;
            std::string err;
            for (std::size_t n = 0; n < inputs.size(); ++n) {
                Hl2RxDsp::RebuildResult r = Hl2RxDsp::buildChannel(
                    inputs[n].cfg, inputs[n].nbKind, inputs[n].nbLevel,
                    inputs[n].nbFill);
                if (!r.channel) {
                    ok = false;
                    failedAt = n;
                    err = r.error;
                    break;   // the set is all-or-nothing; building past the
                             // first failure is waste
                }
                built.push_back(std::move(r));
            }
            const std::size_t failedIndex = ok ? 0 : steps[failedAt].index;

            QMetaObject::invokeMethod(metis, [this, metis, steps, generation,
                                              targetRate, previousRate, ok,
                                              failedIndex, err,
                                              b = std::move(built)]() mutable {
                // ---- I/O THREAD, turn 2: the only step that touches live state ----
                //
                // SUPERSEDED, FAILED, and SUCCEEDED all end the same way for
                // the radio: unless every chain is ready AND this is still the
                // rate being asked for, the register is not written and no
                // published chain is touched. `b` is destroyed on the way out,
                // which closes the new channels on this thread — the thread
                // that owns them.
                const bool current = (m_rateLedger.isCurrent(generation));
                if (!ok || !current) {
                    for (const RebuildStep& st : steps) {
                        if (st.dsp)
                            st.dsp->abandonRebuild();
                    }
                    b.clear();
                } else {
                    // ALL N SUCCEEDED. Install every chain, then command the
                    // radio, in ONE turn of this thread's loop — which is also
                    // the thread EP6 is delivered on, so no block is processed
                    // between the two and no chain is ever fed IQ at a rate it
                    // was not built for by this sequence. (The radio's own
                    // latency to latch the register is a separate, much shorter
                    // window, and is NOT covered here — see finishRateChange().)
                    for (std::size_t n = 0; n < steps.size(); ++n) {
                        if (steps[n].dsp)
                            steps[n].dsp->installRebuiltChannel(std::move(b[n]));
                        else
                            b[n] = Hl2RxDsp::RebuildResult {};   // receiver closed mid-build
                    }
                    // Straight through, not queued: this lambda is ALREADY on
                    // m_metis's thread, so the call is the same turn as the
                    // installs above. The DDC rate lives in the config register
                    // (C0=0x00), latched into the next C&C round. Deliberately
                    // NOT followed by a filter-pipeline reset: sending 0x39 on
                    // every geometry change is what wedged a board hard enough
                    // to need a power cycle (see
                    // MetisClient::requestPipelineReset). The decimation
                    // filters settle on their own within a few blocks.
                    metis->setSampleRate(sampleRateEnum(targetRate));
                    // COMMITTED — written here and nowhere else on this path,
                    // in the same turn as the register write, so the value can
                    // never describe a rate the wire did not get.
                    m_rateLedger.commit(targetRate);
                }

                // WHICH CHAINS THIS CROSSING ACTUALLY COVERED. Identified by
                // pointer, not by index: closeReceiver() erases from the middle
                // of m_rx, so an index captured at snapshot time can be naming a
                // different receiver by the time this returns. Carried to the
                // GUI thread so finishRateChange() can tell a chain this
                // crossing rebuilt from one that was opened while it ran.
                std::vector<QPointer<Hl2RxDsp>> covered;
                covered.reserve(steps.size());
                for (const RebuildStep& st : steps)
                    covered.push_back(st.dsp);

                QMetaObject::invokeMethod(this, [this, ok, generation, targetRate,
                                                 previousRate, failedIndex, err,
                                                 covered = std::move(covered)] {
                    finishRateChange(ok, generation, targetRate, previousRate,
                                     covered, failedIndex, err);
                }, Qt::QueuedConnection);
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

// GUI-thread half of a rate change. Unlike AnanBackend there is no mute
// between the register write and the radio latching the new rate (one C&C
// round of wrong-rate IQ), because muting N chains would share
// setAudioMuted() with the TX mute, which a zoom must not lift. The window's
// length is unmeasured.
void Hl2Backend::finishRateChange(bool ok, quint64 generation, int targetRate,
                                  int previousRate,
                                  const std::vector<QPointer<Hl2RxDsp>>& covered,
                                  std::size_t failedIndex,
                                  const std::string& error)
{
    ananUnkeyEvent(QStringLiteral("finishRateChange"));
    // SUPERSEDED. A newer crossing has already snapshotted its own steps from
    // this receiver set and is running or has run; publishing this one's
    // outcome would report a rate that is no longer being asked for. The I/O
    // thread has already made the same check against the same counter, and
    // installed nothing — this one only stops the REPORT.
    if (!m_rateLedger.isCurrent(generation))
        return;

    if (!ok) {
        // NOTHING TO UNDO ON THE RADIO. The register is written only on the
        // success path, in the same I/O-thread turn that installs the chains,
        // so a failed build never reached the wire and every receiver is still
        // running at previousRate with the chain it always had. All that is
        // wrong is this object's optimistic m_sampleRateHz.
        qWarning() << "Hl2Backend: could not build RX DSP" << failedIndex
                   << "for" << targetRate << "Hz —"
                   << QString::fromStdString(error)
                   << "— staying at" << previousRate << "Hz";
        m_sampleRateHz = previousRate;
        announceReceiverCeilingRevision();
        emitAllPanState();
        return;
    }

    Hl2Settings::setSpanMhz(static_cast<double>(m_sampleRateHz) / 1.0e6);

    // A receiver opened during the build is not in `covered` and was built for
    // the old rate; rebuild it here, synchronously on the GUI thread. Cheap:
    // only receivers opened within one rebuild window.
    for (Receiver& r : m_rx) {
        if (!r.dsp || r.configuredRateHz == targetRate)
            continue;
        // A CHAIN WHOSE OWN BUILD IS STILL IN FLIGHT IS NOT OURS TO RECONCILE.
        //
        // createPanadapter() no longer opens a chain inline — it posts the build
        // to m_dspBuildThread and returns (startReceiverDspBuild()). A receiver
        // opened inside this crossing's window can therefore still be BUILDING
        // when this runs, and the configure() below would then run a second
        // OpenChannel against the process-wide WDSP setup mutex the first one is
        // holding: on the GUI thread, for the length of the build, which is the
        // stall this whole family of changes exists to remove. And it would be
        // pointless as well as slow, because the in-flight build installs over
        // the result the moment it lands.
        //
        // Left to finishReceiverDspBuild(), which re-reads the ledger when its
        // build completes and starts another one if the rate moved under it. The
        // flag is cleared there before that check, so nothing is dropped.
        if (r.dspBuildInFlight)
            continue;
        const bool wasCovered =
            std::any_of(covered.begin(), covered.end(),
                        [&r](const QPointer<Hl2RxDsp>& p) { return p == r.dsp; });
        if (wasCovered) {
            // Rebuilt by this crossing and installed on the I/O thread; only
            // this object's record of it still says the old rate.
            r.configuredRateHz = targetRate;
            continue;
        }

        Hl2RxDsp::Config dc;
        dc.inputSampleRateHz = targetRate;
        dc.fftSize = spectrumFftSizeFor(r.zoomViewHz, targetRate);   // build 230
        dc.audioSampleRateHz = 24000;
        dc.mode = modeFromString(r.mode);
        std::tie(dc.filterLowHz, dc.filterHighHz) = dspFilterHz(r);
        dc.agcMode = wdspAgcMode(r.agcMode);
        dc.maximumAgcGainDb = agcCeilingFor(r);

        std::string err;
        bool built = false;
        Hl2RxDsp* dsp = r.dsp;
        QMetaObject::invokeMethod(dsp, [dsp, &dc, &err, &built] {
            built = dsp->configure(dc, &err);
        }, Qt::BlockingQueuedConnection);
        if (built) {
            r.configuredRateHz = targetRate;
            qCInfo(lcHl2) << "HL2: rebuilt receiver opened during the"
                          << targetRate << "Hz crossing";
        } else {
            // The radio has already moved; this one chain could not follow. Say
            // so rather than leaving it silently decimating for a rate that is
            // no longer on the wire.
            qCWarning(lcHl2) << "HL2: receiver opened during the" << targetRate
                             << "Hz crossing could not be rebuilt —"
                             << QString::fromStdString(err)
                             << "— its audio and spectrum will be wrong until it"
                                " is reconfigured";
        }
    }

    // #5594 (M1): the rate is committed, so the receiver ceiling this radio can
    // honestly offer may have moved with it — maxSlices and maxPanadapters both
    // report it. Announced here rather than at the top of the function because
    // an announcement before the reconfigure could be rolled back below.
    // Guarded: the majority of zooms stay inside one ceiling and say nothing.
    announceReceiverCeilingRevision();

    // A narrower window may no longer contain the slice: the usable passband
    // shrank, and a slice left outside it would sit in the roll-off (or off the
    // display entirely) with nothing to say why it went quiet. Re-running the
    // tune re-centres the NCO only if it has to, and re-emits both states.
    // Every receiver, because the window shrank for all of them at once.
    for (const auto& ids : m_ids.all()) {
        if (const Receiver* r = rx(ids.ddcIndex))
            setSliceFrequency(ids.uiNumber, r->sliceFreqHz);
    }
    notifyOperatingStateChanged();
}

void Hl2Backend::setPanFrameRate(const QString& panId, int fps)
{
    // Straight through to the DSP, which skips the FFT itself when a frame is
    // not due. Queued: the cap is read on the DSP thread.
    //
    // PER PAN, unlike the span: the frame rate is a display cost, not a hardware
    // register, so a background receiver can be paced slowly while the one the
    // operator is watching runs fast. That is worth having at four receivers —
    // four full-rate FFTs is four times the render cost of one.
    //
    // Build 376: STORED first, like the averaging, so that a chain which does
    // not exist yet or is rebuilt on a reconnect gets it (pushPanAveraging).
    // Log aethersdr-20261114-185644 (Protocol 1, build 372): after an
    // automatic reconnect the panadapter received 110..151 frames per 100 ms
    // instead of 2..3; the I/O thread fell behind the radio (71 of 192 kS/s),
    // never left its read loop, and closing the program hung on it.
    const int ddc = ddcForPan(panId);
    Receiver* r = rx(ddc);
    if (!r)
        return;
    r->panFps = std::clamp(fps, 1, 120);
    if (!r->dsp)
        return;
    QMetaObject::invokeMethod(r->dsp, "setSpectrumRateFps", Qt::QueuedConnection,
        Q_ARG(int, r->panFps));
}

void Hl2Backend::setPanAverage(const QString& panId, int average)
{
    // Per pan, like the frame rate: each receiver has its own spectrum.
    // Stored first, so a chain that does not exist yet (or is rebuilt on
    // reconnect) picks it up in pushPanAveraging().
    Receiver* r = rx(ddcForPan(panId));
    if (!r)
        return;
    r->panAverage = std::clamp(average, 0, 100);
    pushPanAveraging(*r);
}

void Hl2Backend::setPanWeightedAverage(const QString& panId, bool on)
{
    Receiver* r = rx(ddcForPan(panId));
    if (!r)
        return;
    r->panWeightedAverage = on;
    pushPanAveraging(*r);
}

void Hl2Backend::pushPanAveraging(const Receiver& r)
{
    if (!r.dsp)
        return;
    // Queued: the spectrum's state is read on the DSP thread (see
    // Hl2Spectrum::setAverageFrames on why no other thread may touch it).
    // Both pushed every time; each is a no-op in Hl2Spectrum when unchanged,
    // so a replay does not throw the running average away.
    QMetaObject::invokeMethod(r.dsp, "setSpectrumAverageMs", Qt::QueuedConnection,
        Q_ARG(int, averageTimeMsForStep(r.panAverage)));
    QMetaObject::invokeMethod(r.dsp, "setSpectrumLogAverage", Qt::QueuedConnection,
        Q_ARG(bool, r.panWeightedAverage));
    // Build 376: the frame-rate cap with them -- every place that brings a
    // new chain up to date calls this function. A no-op when unchanged.
    QMetaObject::invokeMethod(r.dsp, "setSpectrumRateFps", Qt::QueuedConnection,
        Q_ARG(int, std::clamp(r.panFps, 1, 120)));
}

void Hl2Backend::dropAllPanHistory()
{
    ananUnkeyEvent(QStringLiteral("pan history dropped"));
    for (const Receiver& r : m_rx) {
        if (r.dsp)
            QMetaObject::invokeMethod(r.dsp, "dropSpectrumAverage", Qt::QueuedConnection);
    }
}

void Hl2Backend::dropPanAverage(const Receiver& r)
{
    if (!r.dsp || r.panAverage <= 0)
        return;
    QMetaObject::invokeMethod(r.dsp, "dropSpectrumAverage", Qt::QueuedConnection);
}

void Hl2Backend::setKeying(bool key, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    applyKeying(key, operation, completion, false);
    // Build 1049: MOX / PTT holds the key only if the key really went down
    // (a refused key -- band plan, FTX, transmit gate -- holds nothing). The
    // unkey clears the hold in applyKeying().
    if (key)
        m_moxKeyHeld = m_keyed;
}

void Hl2Backend::applyKeying(bool key, const TxCoordinator::Operation& operation,
                            const TxCoordinator::Completion& completion, bool cwBreakIn)
{
    if (!TxCoordinator::Command{operation, key}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    m_lastTxOperation = operation;
    // Keying is gated twice on purpose. capabilities().canTransmit reflects the
    // gate, so the engine guard above the seam already refuses when transmit is
    // off; MetisClient refuses independently at the wire. Neither is trusted to
    // be the only one -- this backend keyed nothing at all until very recently,
    // and the cost of a wrong key is an unintended emission.
    if (!m_txAllowed) {
        if (key)
            qWarning() << "Hl2Backend: key refused — automation bridge is active "
                          "without AETHER_AUTOMATION_ALLOW_TX";
        return;
    }
    // Build 383 (operator, 14.11: "in FTX, transmitting from the program's
    // buttons and from the transceiver is forbidden"): while the FTX mode has
    // the transmitting receiver only its own transmitter may key. The radio's
    // PTT is covered too: the radio reports it, and it is this host's MOX
    // that puts the radio on the air.
    if (key && !m_keyed && ftxKeyRefused()) {
        // Build 1165: with the transmitter shared, a manual key has the
        // priority -- the mode is told to end its transmission and give the
        // transmitter back (it is refused this once).
        {
            const auto& fs = ftx::FtxState::instance();
            if (fs.shareTx && fs.onAir && fs.preempt)
                fs.preempt();
        }
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now - m_txBandWarnMs >= 3000) {
            m_txBandWarnMs = now;
            qCWarning(lcHl2) << "ANAN: transmit refused -- the FTX mode has the transmitter";
            emit configurationWarning(ftxKeyRefusalText());
        }
        return;
    }
    // Build 223: no transmission outside the amateur bands of the band plan.
    if (key && !m_keyed) {
        const Receiver* txRx = rx(m_txDdc);
        const double txHz = m_txWantedHz > 0.0 ? m_txWantedHz : (txRx ? txRx->sliceFreqHz : 0.0);
        if (!txInAmateurBand(txHz) || !fmOffsetBandOk(txHz)) {   // build 1230: the offset too
            warnTxOutOfBand(txHz);
            return;
        }
    }
    // A manual PTT/MOX asserted while Break-In owns the current key transfers
    // that ownership to the operator. The backend is already keyed, so without
    // this explicit handoff the pending CW hang timer would later unkey a PTT
    // that is still being held.
    //
    // The automatic CW path sets m_cwAutoKeyed only AFTER its own applyKeying(true)
    // call below, so that internal key-up cannot be mistaken for manual intent.
    if (key && m_keyed && m_cwAutoKeyed) {
        if (m_cwHangTimer) {
            m_cwHangTimer->stop();
        }
        m_cwAutoKeyed = false;
        m_cwHangCompletion = {};
    }
    // Quiet-microphone advice at unkey. With a reduction-only ALC (#5646) the
    // pre-ALC mic peak is the on-air level. Gated off for EngineGenerated
    // audio (the WSPR beacon has no slider in its path); AX.25 is tagged
    // Microphone and gets the advice, since the slider is its only level
    // control. Once per transmission on the main thread, never per block.
    if (m_keyed && !key) {
        // Margin below alcTargetPeak that counts as quiet. Measured
        // (d81b-speech-pauses-alc, hpsdrsim loopback, not on air): speech
        // crest 18.87 dB (sd 0.80), burst spread <= 0.91 dB, and unity slider
        // peaks 19.56-19.67 dB below target (-21.08/-20.97 dBFS vs
        // 20*log10(0.85) = -1.4116 dBFS). So the margin must stay below
        // 19.56 dB or unity operators are never told. 12.0 is chosen: fires on
        // unity with 7.6 dB to spare, well clear of the measured noise. Only
        // bounded from one side; a leg at slider ~74 would bracket it.
        constexpr double kQuietMarginBelowTargetDb = 12.0;
        const double targetDbfs =
            20.0 * std::log10(std::max(1e-9, m_alcTargetPeak));
        const double quietBelowDbfs = targetDbfs - kQuietMarginBelowTargetDb;
        // Not for client-leveled transmissions. The reason is no longer that the
        // ALC is bypassed there — the mic and client paths are identical now
        // that the ceiling is unity on both. It is that the ADVICE is wrong: a
        // TCI/DAX client's transmit level is set in the client (WSJT-X's Pwr
        // slider and the rest), and "raise mic gain" would send an operator to a
        // control that is not the one holding their level down.
        if (!m_txAudioClientLeveled && !m_txAudioEngineGenerated
            && m_txMicPeakMaxDbfs > -139.0f
            && m_txMicPeakMaxDbfs < static_cast<float>(quietBelowDbfs)) {
            // Only advise raising mic gain if the remaining slider travel
            // covers the shortfall; derived from the mapping so it stays true
            // if either changes.
            const double shortfallDb = targetDbfs - m_txMicPeakMaxDbfs;
            const double travelLeftDb =
                micSliderToGainDb(100) - micSliderToGainDb(m_micLevel);
            if (travelLeftDb >= shortfallDb) {
                qCInfo(lcHl2) << "HL2 TX: microphone peaked at" << m_txMicPeakMaxDbfs
                              << "dBFS for the whole transmission, about"
                              << shortfallDb
                              << "dB under the ALC target of" << targetDbfs
                              << "dBFS — the ALC only reduces, so that audio went"
                                 " out quiet. Raise mic gain (currently"
                              << m_micLevel << "of 100).";
            } else {
                qCInfo(lcHl2) << "HL2 TX: microphone peaked at" << m_txMicPeakMaxDbfs
                              << "dBFS for the whole transmission, about"
                              << shortfallDb
                              << "dB under the ALC target of" << targetDbfs
                              << "dBFS, and mic gain is at" << m_micLevel
                              << "of 100 with only" << travelLeftDb
                              << "dB of travel left — the slider cannot close"
                                 " this. Raise the microphone's own level"
                                 " (AetherVoice input gain, or the mic's own"
                                 " control) instead.";
            }
        }
    }
    if (key) {
        m_txMicPeakMaxDbfs = -140.0f;
        // A new transmission decides afresh whether it is client-leveled; the
        // first submitTxAudio() block of the over re-marks it.
        m_txAudioClientLeveled = false;
        m_txAudioEngineGenerated = false;
        // Start each transmission's peak hold from nothing, rather than trusting
        // the unkeyed branch in publishTelemetry() to have already walked it
        // down. Telemetry is 10 Hz, so a key inside 100 ms of the previous unkey
        // can arrive before any no-carrier sample does, and the new over would
        // open displaying the old one's peak.
        m_fwdPeakWatts = 0.0;
        m_fwdMeterW = 0.0;   // build 231
        m_fwdPeakHist.clear();
    }

    const bool keyChanged = m_keyed != key;
    // Build 719: PROC's compressor starts each over from a clean envelope.
    if (keyChanged && key)
        m_procCompResetIo.store(true, std::memory_order_release);
    // ANAN-100D port: FDV over. Key-down starts the modulator; a key-up that
    // was not deferred for the end-of-over (MainWindow holds PTT through it
    // via the PTT-off hook) still tells libfdv the over has ended.
    if (keyChanged && m_fdv && m_fdv->loaded()) {
        if (key && fdv::FdvState::instance().sliceId >= 0) {
            m_fdvStopSent = false;
            fdv::FdvState::instance().eooRequested = false;
            m_fdv->txStart();
            if (m_codecComp) {
                // Build 374: never while a block is in process() on another thread.
                std::lock_guard<std::mutex> lock(m_fdvTxMutex);
                m_codecComp->reset();   // build 343: each over from a clean envelope
            }
        } else if (!key && m_fdv->txRunning() && !m_fdvStopSent) {
            m_fdvStopSent = true;
            m_fdv->txStop();
        }
        // At once, not at the next fdvTick: the first mic blocks of the over
        // must already go to libfdv (transmit thread).
        if (m_txEngine)
            m_txEngine->setFdvTxRunning(m_fdv->txRunning());
    }
    // The receive path keeps describing the operator's own transmission for a
    // measured 178-285 ms after this point (FINDINGS.md FIND-16, run
    // d83-unkey-transient), so anything the converter reports inside that
    // window is about the transmitter rather than the antenna. The automatic
    // gain control reads this; nothing else does.
    if (keyChanged && !key) {
        m_sinceUnkey.start();
    }
    if (keyChanged) {
        // ANAN-100D port: unkey test.
        if (!m_ukTimer) {
            m_ukTimer = new QTimer(this);
            m_ukTimer->setInterval(25);
            connect(m_ukTimer, &QTimer::timeout, this, [this] { ananUnkeyTraceSample(); });
        }
        if (key) {
            m_ukKeyed = true;
            m_ukPost = false;
            m_ukRows.clear();
            m_ukCur = {};
            m_ukUnkeyRow = -1;
            m_ukEvents.clear();
            m_ukTimer->start();
        } else if (m_ukKeyed) {
            m_ukKeyed = false;
            m_ukPost = true;
            m_ukClock.start();
            m_ukUnkeyRow = static_cast<int>(m_ukRows.size());
            m_ukEvents << QStringLiteral("+0 unkey (host MOX off%1)")
                              .arg(m_radioPtt ? QStringLiteral(", radio PTT still on") : QString());
            m_ukIqRate.store(m_sampleRateHz, std::memory_order_relaxed);
            m_ukIqArm.store(true, std::memory_order_release);
        }
    }
    m_keyed = key;
    m_keyedIo.store(key, std::memory_order_relaxed);
    // Build 224: a TX frequency held during the over (outside the bands) is
    // written now, so the register follows the dial again.
    if (!key && m_txWantedHz > 0.0 && m_txWantedHz != m_txTrueHz)
        QTimer::singleShot(0, this, [this] { setTxFrequency(m_txWantedDialHz); });
    if (m_txEngine)
        m_txEngine->setKeyed(key);
    // ANAN-100D port (operator: "after TX the transmit signals stay on the
    // panadapter"; then "it resets twice -- once, the first"): the receivers'
    // FFT history describes our own transmission, so it is dropped once at
    // each key edge.
    if (keyChanged) {
        if (key) {   // the S-meter's level before the over (lowest of ~0.6 s)
            for (std::size_t i = 0; i < m_smHist.size(); ++i) {
                double lo = 999.0;
                for (const auto& e : m_smHist[i])
                    lo = std::min(lo, e.second);
                m_smPreTx[i] = lo < 999.0 ? lo : -200.0;
                m_smHist[i].clear();
            }
        }
        if (m_ps)   // PureSignal: SetPSMox and the feedback gate follow the key
            m_ps->setKeyed(key, m_ananCwTxSilent.load(std::memory_order_relaxed), m_tuning);   // build 838
        // Build 632: a voice / TUNE unkey keeps MOX for the RF Delay tail
        // (P2Transport::setMox), so the receivers are released when MOX
        // actually drops. CW (break-in, host CW, the radio's keyer) at once.
        m_unkeyRfTailMs = (!key && !cwBreakIn && !m_ananCwTxSilent.load(std::memory_order_relaxed))
            ? std::max(0, m_ananRfDelayMs) : 0;
        const quint32 relGen = ++m_rxReleaseGen;
        // ANAN fork build 881: a receiver that stays audible on the
        // transmission (Auto Mute off for it) keeps its AGC running and is
        // not blanked -- it is heard as on receive. Decided at the key edge.
        std::vector<bool> audibleOnTx(m_rx.size(), false);
        if (key && !m_txMonitor && ananAnyRxAudibleOnTx()) {
            for (std::size_t i = 0; i < m_rx.size(); ++i)
                audibleOnTx[i] = ananRxAudibleOnTx(static_cast<int>(i));
        }
        // Build 971: for the codec mixer (MON alone on the radio's speaker).
        m_rxAudibleOnTxIo.store(key && (m_txMonitor || ananAnyRxAudibleOnTx()),
                                std::memory_order_relaxed);
        for (std::size_t i = 0; i < m_smAudibleOnTx.size(); ++i)   // build 1169
            m_smAudibleOnTx[i] = key && i < audibleOnTx.size() && audibleOnTx[i];
        auto agcHold = [this, key, audibleOnTx] {
            for (std::size_t i = 0; i < m_rx.size(); ++i) {   // full duplex: AGC held, all else runs
                const Receiver& r = m_rx[i];
                if (!r.dsp)
                    continue;
                const bool audible = key && i < audibleOnTx.size() && audibleOnTx[i];
                QMetaObject::invokeMethod(r.dsp, "setAgcTxHold", Qt::QueuedConnection,
                                          Q_ARG(bool, key && !audible));
                if (audible)
                    QMetaObject::invokeMethod(r.dsp, "endPressBlank", Qt::QueuedConnection);
            }
        };
        if (m_unkeyRfTailMs > 0) {
            QTimer::singleShot(m_unkeyRfTailMs, Qt::PreciseTimer, this, [this, relGen, agcHold] {
                if (relGen == m_rxReleaseGen && !m_keyed)
                    agcHold();
            });
        } else {
            agcHold();
        }
        // ANAN-100D port (operator, 31.10): the FFT history is never dropped
        // at a key edge -- a restarted average has to accumulate again and
        // shows as a burst on the panadapter. (DUP proved it: no burst.)
        std::lock_guard<std::mutex> lock(m_codecMixMutex);
        m_monFifo.clear();   // MON of this over only
        m_monPrimed = false;
        // MON diagnostics: its state at key-down, what it played at unkey.
        if (key) {
            qInfo().nospace() << "Hl2Backend: ANAN MON at key-down: " << (m_monEnabled ? "on" : "off")
                              << ", level " << m_monLevel << (m_txMonitor ? ", receivers monitor" : "")
                              << ", to " << (m_codecIoMixActive ? "codec + PC" : "PC");
            m_monDiagN = 0;
            m_monDiagPk = 0.0f;
        } else if (m_monEnabled || m_monDiagN > 0 || m_monCodecPushed > 0) {
            // Build 971: also when MON was switched off before the unkey,
            // and what the radio's codec got of it.
            qInfo().nospace() << "Hl2Backend: ANAN MON this over: " << m_monDiagN
                              << " samples (24 kHz), peak "
                              << (m_monDiagPk > 0.0f ? 20.0f * std::log10(m_monDiagPk) : -140.0f)
                              << " dBFS after the MON level; codec: " << m_monCodecPushed
                              << " in, " << m_monCodecPlayed << " played, peak "
                              << (m_monCodecPk > 0.0f ? 20.0f * std::log10(m_monCodecPk) : -140.0f)
                              << " dBFS, " << m_monCodecTrimmed << " trimmed, "
                              << m_monCodecStarved << " blocks starved, " << m_monCodecUnprimes
                              << " re-primes, blocks via AetherRX feed " << m_monCodecFeedBlocks
                              << " / raw mix " << m_monCodecRawBlocks;
        }
        m_monCodecPushed = m_monCodecTrimmed = m_monCodecPlayed = 0;
        m_monCodecStarved = m_monCodecUnprimes = 0;
        m_monCodecFeedBlocks = m_monCodecRawBlocks = 0;
        m_monCodecPk = 0.0f;
    }
    // Manual PTT is already mirrored optimistically by RadioModel, but CW
    // break-in keys inside this backend. Publish that edge so the TX
    // indicator, TCI clients and receive-side TX gates see the real state.
    // TransmitDelta::mox is observed state, not client intent, so this does
    // not start microphone capture or feed a second key command back down.
    publishTransmitState();
    // Mute receive audio while keyed: the HL2 hears its own transmission, and
    // with an open mic that closes an acoustic feedback loop. Muted at the
    // demodulator (clocked with silence) so the spectrum keeps running and
    // nothing drains on unkey. Every receiver, since all share the antenna,
    // unless the TX audio monitor is on (radiocert's sideband stage
    // demodulates our own transmission).
    // A PTT the radio itself still reports keeps the mute through a host unkey.
    const bool muteWhileKeyed = (key || m_radioPtt) && !m_txMonitor;
    // The edges are asymmetric (#5497). Key down mutes here, first. Key up
    // releases at the bottom, after the MOX-off is queued, then holds past the
    // T/R turnaround (releaseRxAudioMuteAfterHold()). Receivers and
    // MetisClient share m_ioThread, so queued calls deliver in posting order.
    // A timer, because there is no T/R-complete signal: Ep6Response::ptt is
    // cw_on | ext_ptt, which a host MOX never raises.
    if (muteWhileKeyed) {
        if (m_unkeyUnmuteTimer) {
            m_unkeyUnmuteTimer->stop();   // a re-key inside the hold cancels it
        }
        // ANAN fork build 881 (operator, 28.11: Thetis' "Auto Mute RX2 on
        // TX" and "Auto Mute RX1 on VFO B TX", for our receivers A ... D). When
        // a receiver stays audible, the over mutes the others one by one
        // (txMuted: out of the mix and of the radio speaker) instead of the
        // receive audio as a whole; released after the hold as the whole one.
        if (ananAnyRxAudibleOnTx()) {
            if (m_rxAudioMuted)
                applyRxAudioMute(false);   // the previous over's hold
            bool changed = false;
            for (std::size_t i = 0; i < m_rx.size(); ++i) {
                const bool mute = !ananRxAudibleOnTx(static_cast<int>(i));
                if (m_rx[i].txMuted != mute) {
                    m_rx[i].txMuted = mute;
                    changed = true;
                }
            }
            if (changed) {
                pushAudioMix();
                ananPushCodecMix();
            }
        } else {
            applyRxAudioMute(true);
        }
    }
    // Drop whatever was already queued for the mix. On unkey these would be the
    // stalest blocks in the buffer and would play out ahead of live audio.
    for (auto& q : m_mixPending)
        q.clear();
    for (auto& q : m_mixPendingSub)   // build 513
        q.clear();
    if (m_audioMixer)   // build 373
        m_audioMixer->flushAll();

    // While keyed the shared filter board must follow the TRANSMIT receiver
    // rather than the agree-or-bypass receive policy — see applyBandFilter().
    // A re-key inside the transmit tail cancels the tail: the carrier continues.
    if (key) {
        cancelTxTail();
        applyBandFilter("key");
    }

    // A voice key must not inherit a TUNE carrier (the packet builder prefers
    // the tone over audio). Only a tone TUNE raised is cleared; an explicitly
    // requested tone is the operator's to key.
    if (key && !m_tuning && m_toneFromTune)
        setTxTestTone(0.0, 0.0, operation);
    bool wasTuning = false;
    if (!key) {
        if (m_cwHangTimer) {
            m_cwHangTimer->stop();
        }
        m_cwHangCompletion = {};
        m_cwAutoKeyed = false;
        // Every unkey ends tune, so drive is restored here rather than in
        // setTune(): the TX watchdog, key verb, MOX/PTT coordinator and
        // disconnect reset all call setKeying(false) directly.
        wasTuning = m_tuning;
        m_tuning = false;
        RttyTx::instance().setTuneHold(false);   // build 1109
        m_tuneOperation = {};
        m_moxKeyHeld = false;   // build 1049: every unkey ends the MOX hold too
        // Cleared on EVERY unkey, not only a tuning one, and unconditionally
        // rather than behind `wasTuning`: this is the single point every unkey
        // path converges on (the comment above enumerates them), and a tune
        // request left standing is a bit the radio re-reads on the next key —
        // a tuner that starts on the operator's next voice transmission.
        applyAtuTuneRequest(false);
        // ANAN fork build 973 (operator, 04.12: "is it set back to 0 when the
        // button is released, and does the packet go out again?"): the same
        // for the ANAN tuner bits (P2 General byte 58 bit 1 + ClientControl,
        // P1 C2 0x10). setTune(false) clears them, but a TUNE ended by the TX
        // watchdog, the MOX / PTT coordinator or a key verb comes straight
        // here. No-op when already clear (P2Transport::setTunerStart).
        if (m_metis)
            QMetaObject::invokeMethod(m_metis, "setTunerStart", Qt::QueuedConnection,
                                      Q_ARG(bool, false));
        // Build 975: a two-tone TUNE ended any way -- the generator off, or
        // the next voice over would carry the tones.
        if (m_tuneTwoToneActive)
            ananTuneTwoTone(false);
    }
    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, [metis = m_metis, key, operation, cwBreakIn] {
            if (cwBreakIn) {
                metis->setCwMox(key, operation);
            } else {
                metis->setMox(key, operation);
            }
        }, Qt::QueuedConnection);
    }
    // The receive filter and an owed RF drive wait out the radio's transmit
    // tail (see kTxTailHoldMs), armed only after the MOX-off is queued.
    if (!key) {
        if (keyChanged || wasTuning) {
            beginTxTail();
        } else if (!m_txTailPending) {
            applyBandFilter("unkey");
        }
    }
    // Release only now, after the MOX-off is queued, so even a zero hold
    // posts behind it; the hold covers the control-packet wait, network hop,
    // T/R relay and PA decay. Armed by the key-up edge (keyChanged), not the
    // unkeyed state: a redundant setKeying(false) must not restart the timer.
    // Redundant unkeys happen (requestTransmitStop() calls stopTune() then
    // setMox(false); pushInitialState() too) and nothing upstream filters them.
    if (!muteWhileKeyed) {
        if (key) {
            // KEY DOWN WITH THE TX AUDIO MONITOR ON. muteWhileKeyed is false
            // only because the monitor asked to HEAR the transmitter. There is
            // no turnaround at a key-down and so nothing to wait for: anything
            // still held is released NOW rather than deferred into a fresh
            // hold. Normally a no-op, because the monitor path already
            // unmuted; it is here so that it stays a no-op.
            if (m_unkeyUnmuteTimer) {
                m_unkeyUnmuteTimer->stop();
            }
            if (m_rxAudioMuted || ananAnyTxMuted()) {   // build 881
                applyRxAudioMute(false);
            }
        } else if (cwBreakIn && m_cwHangTimer
                   && m_cwHangTimer->interval() < m_unkeyUnmuteHoldMs) {
            // CW full break-in with a hang shorter than the hold skips the hold
            // (#5850), or the hold would outlast the inter-element space and
            // kill QSK. Uses m_cwHangTimer's interval (the configured hang).
            // Longer hangs and semi-break-in get the ordinary hold. Cost: the
            // receiver hears PA decay per element; inter-element space
            // (1200/WPM ms) falls below the 70 ms hold at ~17 WPM.
            if (m_unkeyUnmuteTimer) {
                m_unkeyUnmuteTimer->stop();
            }
            if (m_rxAudioMuted || ananAnyTxMuted()) {   // build 881
                applyRxAudioMute(false);
            }
        } else if (keyChanged) {
            // THE ONE TRUE KEY-UP EDGE, and the only site allowed to arm a
            // hold.
            releaseRxAudioMuteAfterHold();
        } else if (!m_unkeyUnmuteTimer || !m_unkeyUnmuteTimer->isActive()) {
            // A redundant unkey with no hold running — an unmuted chain, or one
            // whose hold has already expired. Kept going through the helper so
            // both settle exactly as they always did.
            releaseRxAudioMuteAfterHold();
        }
        // else: a redundant unkey INSIDE a running hold. Leave the timer
        // exactly as the real edge armed it; restarting it is the defect above.
    }
    if (!key) {
        // Drop buffered audio on unkey so the next transmission does not open
        // with the tail of the previous one. BOTH stages hold audio and both
        // have to be cleared: the modulator's input buffer and filter history,
        // AND the wire queue behind it.
        //
        // Resetting only the modulator was not enough, and the gap was visible
        // on hardware — a key with no audio at all still produced ~1000 counts
        // of forward power for a moment, which was the previous transmission's
        // last half second going out on the air.
        if (m_txDsp) {
            QMetaObject::invokeMethod(m_txDsp, [dsp = m_txDsp, operation] {
                if (operation.permitsCleanup()) {
                    dsp->reset();
                }
            }, Qt::QueuedConnection);
        }
        if (m_metis) {
            QMetaObject::invokeMethod(m_metis, [metis = m_metis, operation] {
                if (operation.permitsCleanup()) {
                    metis->flushTxIq();
                }
            }, Qt::QueuedConnection);
        }
        if (m_metis) {
            QMetaObject::invokeMethod(m_metis, [metis = m_metis, operation] {
                if (operation.permitsCleanup()) {
                    metis->clearCwKeying();
                }
            }, Qt::QueuedConnection);
        }
    }
    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, [completion] { completion.finish(); }, Qt::QueuedConnection);
    }
}

void Hl2Backend::setCwKeying(bool down, bool breakIn, int breakInDelayMs, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    if (!TxCoordinator::Command{operation, down}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (!m_txAllowed) {
        if (down) {
            qWarning() << "Hl2Backend: CW key refused — automation bridge is active "
                          "without AETHER_AUTOMATION_ALLOW_TX";
        }
        return;
    }

    const Receiver* txReceiver = rx(m_txDdc);
    const QString mode = txReceiver ? txReceiver->mode.toUpper() : QString();
    if (mode != QLatin1String("CW") && mode != QLatin1String("CWU")
        && mode != QLatin1String("CWL")) {
        // A key binding pressed in SSB must not become an unmodulated carrier.
        // Release still clears a previously-held edge during a mode change.
        if (down) {
            qCWarning(lcHl2) << "HL2 CW key ignored outside CW mode:" << mode;
            return;
        }
    }

    // ANAN fork build 850: on an ANAN with the radio's keyer on, the key goes
    // to that keyer as its CWX line (P2Transport::setCwKeyDown, Thetis
    // SetCWX), and the radio's keyer has break-in: without break-in here and
    // without MOX the line would key the transmitter by itself, where the
    // host carrier gave no RF. So that press is dropped.
    if (down && !breakIn && !m_keyed && !anan::AnanUiState::instance().hermesLite
        && m_ananCwTxSilent.load(std::memory_order_relaxed) && !m_tuning) {
        qCInfo(lcHl2) << "ANAN CW key without break-in and without MOX: no transmission";
        return;
    }

    if (m_cwHangTimer) {
        m_cwHangTimer->stop();
    }
    m_cwHangCompletion = {}; // a fresh element supersedes that local hang
    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, [metis = m_metis, down, operation, completion] {
            metis->setCwKeyDown(down, operation);
        }, Qt::QueuedConnection);
    }

    if (down) {
        // Full break-in raises MOX on the first element and keeps it through
        // the configured inter-element hang. With break-in off, CW only rides
        // an MOX/PTT the operator already asserted — matching Flex behavior and
        // piHPSDR's software-keyer path.
        if (breakIn && !m_keyed) {
            applyKeying(true, operation, {}, true);
            m_cwAutoKeyed = true;
        }
        return;
    }

    if (m_cwAutoKeyed && m_cwHangTimer) {
        // Preserve the complete five-millisecond fall even when the sidebar is
        // set to zero delay; otherwise MOX could fall before the shaped tail is
        // emitted. The configured delay remains the dominant hang at normal
        // operating values.
        constexpr int kCwEnvelopeReleaseMs = 6;
        m_cwHangOperation = operation;
        m_cwHangCompletion = completion;
        m_cwHangTimer->start(std::max(kCwEnvelopeReleaseMs,
                                      std::clamp(breakInDelayMs, 0, 2000)));
    } else if (!m_keyed && m_metis) {
        // A break-in-off key press without manual PTT produced no RF. Do not
        // leave CW owning the IQ stream after its release, or a later voice MOX
        // would correctly key but transmit only silence.
        QMetaObject::invokeMethod(m_metis, [metis = m_metis, operation] {
            if (operation.permitsCleanup()) {
                metis->clearCwKeying();
            }
        }, Qt::QueuedConnection);
    }
}

// ANAN fork build 608: the program's text keyer (see the header).
QString Hl2Backend::sendCwText(const QString& text, const TxCoordinator::Operation& operation,
                               const TxCoordinator::Completion& completion)
{
    if (text.trimmed().isEmpty()) {
        completion.finish();
        return {};
    }
    if (!m_txAllowed)
        return QStringLiteral("transmit is not allowed");
    const Receiver* txReceiver = rx(m_txDdc);
    const QString mode = txReceiver ? txReceiver->mode.toUpper() : QString();
    if (mode != QLatin1String("CW") && mode != QLatin1String("CWU")
        && mode != QLatin1String("CWL"))
        return QStringLiteral("the transmit slice is not in CW");
    if (!TxCoordinator::Command{operation, true}.permitsDispatch(TxCoordinator::monotonicMs()))
        return QStringLiteral("the transmit operation has ended");
    if (!m_metis)
        return QStringLiteral("the radio is not connected");

    if (!m_cwTextKeyer) {
        m_cwTextKeyer = std::make_unique<CwxLocalKeyer>();
        // Worker thread: each edge straight to the radio link's thread, not
        // through this (GUI) thread, so the element timing holds.
        m_cwTextKeyer->setOnKeyDownChange([this](bool down, std::chrono::steady_clock::time_point) {
            if (auto* metis = m_metis) {
                TxCoordinator::Operation op;
                {
                    std::lock_guard<std::mutex> lock(m_cwTextOpMutex);
                    op = m_cwTextOperation;
                }
                QMetaObject::invokeMethod(metis, [metis, down, op] {
                    metis->setCwKeyDown(down, op);
                }, Qt::QueuedConnection);
            }
        });
        m_cwTextKeyer->setOnIdle([this] {
            const quint64 gen = m_cwTextGen.load(std::memory_order_acquire);
            QMetaObject::invokeMethod(this, [this, gen] { cwTextIdle(gen); }, Qt::QueuedConnection);
        });
    }

    // MOX as break-in raises it for the first element; a hang still running
    // from the last text or element is cancelled -- the carrier continues.
    if (m_cwHangTimer)
        m_cwHangTimer->stop();
    const bool raiseMox = !m_keyed;
    if (raiseMox) {
        applyKeying(true, operation, {}, /*cwBreakIn=*/true);
        m_cwAutoKeyed = true;
    }
    {
        std::lock_guard<std::mutex> lock(m_cwTextOpMutex);
        m_cwTextOperation = operation;
    }
    m_cwTextActive = true;
    // Build 927: no voice while the macro is sent (closed at its end / abort).
    static_cast<anan::P2Transport*>(m_metis)->setMacroVoiceGate(true);
    m_cwTextCompletions.push_back(completion);
    const int wpm = std::clamp(m_cwTextWpm.load(std::memory_order_relaxed), 5, 63);
    qCInfo(lcHl2).nospace() << "ANAN CW text keyer: \"" << text << "\" at " << wpm << " WPM"
                            << (raiseMox ? ", MOX raised" : "");
    // ANAN fork build 907: where the PC makes the CW carrier (a Red Pitaya,
    // the Hermes-Lite 2) the text is keyed by the transport in the TX samples
    // themselves -- the radio's sample clock, no edge timing on the PC
    // (P2Transport::queueHostCwText). The rest take the CWX line from the
    // text keyer below.
    if ((m_metis && m_metis->radioIgnoresCwLines()) || anan::AnanUiState::instance().hermesLite) {
        connect(m_metis, &hl2::MetisClient::hostCwTextDone, this, &Hl2Backend::onHostCwTextDone,
                Qt::UniqueConnection);
        const std::vector<std::pair<bool, int>> units = CwxLocalKeyer::keyingUnits(text);
        // Build 908: the CW applet's hang, held in the stream by the transport
        // only when this keyer raised the MOX (not under an operator's / a
        // client's own PTT).
        const int hangMs = m_cwAutoKeyed
            ? std::clamp(AppSettings::instance().value(QStringLiteral("AnanHangTime"), 250).toInt(), 10, 1000)
            : 0;
        QMetaObject::invokeMethod(m_metis, [metis = m_metis, units, wpm, hangMs, operation] {
            metis->queueHostCwText(units, wpm, hangMs, operation);
        }, Qt::QueuedConnection);
        return {};
    }
    // As the break-in path does: the first element goes with the MOX (the
    // radio's TX/RX switching is in its own firmware timing).
    m_cwTextKeyer->start(text, wpm);
    return {};
}

void Hl2Backend::finishCwTextCompletions()
{
    auto done = std::exchange(m_cwTextCompletions, {});
    for (const TxCoordinator::Completion& c : done)
        c.finish();
}

void Hl2Backend::onHostCwTextDone()
{
    // Build 907: the transport keyed the whole queued text (or refused it).
    // Build 908: and the CW hang after it, on the air -- so the MOX falls
    // now (the carrier's 5 ms fall), not after a second hang.
    cwTextIdle(m_cwTextGen.load(std::memory_order_acquire), 6);
}

void Hl2Backend::cwTextIdle(quint64 gen, int hangOverrideMs)
{
    if (gen != m_cwTextGen.load(std::memory_order_acquire) || !m_cwTextActive)
        return;
    m_cwTextActive = false;
    if (m_metis)   // build 927: the macro is out, the voice path is open again
        static_cast<anan::P2Transport*>(m_metis)->setMacroVoiceGate(false);
    // The text is out: MOX falls after the CW hang time (the CW applet's
    // "Hang time", the radio keyer's too), as after the last paddle element;
    // the deliveries complete with that unkey, as break-in's key-up does.
    if (m_cwAutoKeyed && m_cwHangTimer) {
        const int hangMs = hangOverrideMs >= 0
            ? hangOverrideMs
            : std::clamp(AppSettings::instance()
                             .value(QStringLiteral("AnanHangTime"), 250).toInt(), 10, 1000);
        auto pending = std::make_shared<std::vector<TxCoordinator::Completion>>(
            std::exchange(m_cwTextCompletions, {}));
        {
            std::lock_guard<std::mutex> lock(m_cwTextOpMutex);
            m_cwHangOperation = m_cwTextOperation;
        }
        m_cwHangCompletion = TxCoordinator::Completion([pending] {
            for (const TxCoordinator::Completion& c : *pending)
                c.finish();
        });
        m_cwHangTimer->start(hangMs);
    } else {
        finishCwTextCompletions();
    }
}

void Hl2Backend::abortCwText(const TxCoordinator::Operation& operation,
                             const TxCoordinator::Completion& completion)
{
    m_cwTextGen.fetch_add(1, std::memory_order_acq_rel);   // a pending start or idle is void
    if (m_cwTextKeyer)
        m_cwTextKeyer->stop();
    if (m_metis) {   // build 907: the transport's own text
        QMetaObject::invokeMethod(m_metis, [metis = m_metis] { metis->abortHostCwText(); },
                                  Qt::QueuedConnection);
    }
    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, [metis = m_metis, operation] {
            metis->setCwKeyDown(false, operation);
        }, Qt::QueuedConnection);
    }
    const bool wasActive = std::exchange(m_cwTextActive, false);
    if (m_metis)   // build 927
        static_cast<anan::P2Transport*>(m_metis)->setMacroVoiceGate(false);
    finishCwTextCompletions();
    if (wasActive && m_cwAutoKeyed && m_cwHangTimer) {
        m_cwHangOperation = operation.permitsCleanup() ? operation : m_cwTextOperation;
        m_cwHangCompletion = {};
        m_cwHangTimer->start(6);   // the 5 ms fall of the carrier, then MOX off
    }
    completion.finish();
}

void Hl2Backend::setCwSpeed(int wpm)
{
    // Build 851: up to the CW applet's 63 WPM.
    m_cwTextWpm.store(std::clamp(wpm, 5, 63), std::memory_order_relaxed);
}

double Hl2Backend::ananDdcHzForSlice(int sliceId) const
{
    const Receiver* r = rx(ddcForSlice(sliceId));
    return r ? r->ncoHz : 0.0;
}

bool Hl2Backend::ananRadioKeyerOn() const noexcept
{
    return !anan::AnanUiState::instance().hermesLite
           && m_ananCwTxSilent.load(std::memory_order_relaxed);
}

void Hl2Backend::ananCwPaddleBits(bool dot, bool dash)
{
    if (!m_txAllowed)
        dot = dash = false;
    if (auto* metis = m_metis) {
        QMetaObject::invokeMethod(metis, "setCwPaddleBits", Qt::QueuedConnection,
                                  Q_ARG(bool, dot), Q_ARG(bool, dash));
    }
}

// Build 223: the RF span of the transmission at `hz` in the TX receiver's mode.
std::pair<double, double> Hl2Backend::txSpanHz(double hz) const
{
    const Receiver* txRx = rx(m_txDdc);
    const QString mode = (txRx ? txRx->mode : QStringLiteral("USB")).toUpper();
    const auto [lo, hi] = effectiveTxPassband(mode);
    if (mode.startsWith(QLatin1String("CW")))
        return {hz, hz};
    if (mode == QLatin1String("LSB") || mode == QLatin1String("DIGL"))
        return {hz - hi, hz - lo};
    if (mode == QLatin1String("AM") || mode == QLatin1String("SAM") || mode == QLatin1String("DSB"))
        return {hz - hi, hz + hi};
    if (mode == QLatin1String("FM") || mode == QLatin1String("NFM"))   // Carson: deviation + audio
        return {hz - hi - hl2::kTxFmDeviationHz, hz + hi + hl2::kTxFmDeviationHz};
    // Build 1109: RTTY -- the carrier kMarkAudioHz below the mark (the
    // receiver's frequency), the tones above it (setTxFrequency).
    if (mode == QLatin1String("RTTY"))
        return {hz - RttyTx::kMarkAudioHz + lo, hz - RttyTx::kMarkAudioHz + hi};
    return {hz + lo, hz + hi};   // USB, DIGU and the rest
}

// Built-in until the band plan arrives: every amateur allocation of the
// three IARU regions (the ANAN tunes to 55 MHz). Build 1230: a function, for
// fmOffsetBandOk() too.
static const std::vector<std::pair<double, double>>& allRegionTxBands()
{
    static const std::vector<std::pair<double, double>> kAllRegions = {
        {135'700, 137'800},     {472'000, 479'000},     {1'800'000, 2'000'000},
        {3'500'000, 4'000'000}, {5'250'000, 5'450'000}, {7'000'000, 7'300'000},
        {10'100'000, 10'150'000}, {14'000'000, 14'350'000}, {18'068'000, 18'168'000},
        {21'000'000, 21'450'000}, {24'890'000, 24'990'000}, {28'000'000, 29'700'000},
        {50'000'000, 54'000'000}};
    return kAllRegions;
}

bool Hl2Backend::txInAmateurBand(double hz) const
{
    if (hz <= 0.0)
        return false;
    const auto [lo, hi] = txSpanHz(hz);
    return hzInAmateurBand(lo, hi);
}

bool Hl2Backend::hzInAmateurBand(double lo, double hi) const
{
    if (lo <= 0.0)
        return false;
    // Through a transverter: as Thetis does (console.cs CheckValidTXFreq:
    // "if (extended || tx_xvtr_index > -1) return true"), the region's band
    // limits are NOT applied -- the transverter the operator configured is
    // the limit: it has to be valid, to carry this frequency on an IF inside
    // the radio's coverage (forRf), and not to be set RX Only.
    // Build 378 (a user in Russia, 14.11: refused on his transverter "because
    // it is forbidden in the USA"). Until now a built-in list of VHF/UHF/SHF
    // allocations was checked here (build 317), and the refusal named the HF
    // band plan whatever its real reason was (transmitRefusalText()).
    if (const anan::Xvtr* x = anan::AnanXvtrStore::instance().forRf(lo, m_tuningMinHz, m_tuningMaxHz))
        return !x->rxOnly;
    // ANAN fork build 649 (operator, 23.11: "for the RZ3QS branch, transmit
    // without limits on any frequency"). The branch is the FreeDV text field
    // reading RZ3QS (as the AeRX / AeTX buttons, builds 606 / 612): no band
    // limits at all -- the radio's own coverage still bounds the tuning, and
    // a transverter set RX Only (above) still refuses.
    if (fdv::FdvState::instance().callsign == QLatin1String("RZ3QS"))
        return true;
    const auto& bands = m_txBandsHz.empty() ? allRegionTxBands() : m_txBandsHz;
    for (const auto& [bLo, bHi] : bands) {
        if (lo >= bLo - 0.5 && hi <= bHi + 0.5)
            return true;
    }
    return false;
}

bool Hl2Backend::fmOffsetBandOk(double txHz) const
{
    if (m_fmOffsetApplied == 0.0 || txHz <= 0.0)
        return true;
    const double dial = m_txWantedDialHz;
    if (dial <= 0.0)
        return true;
    // Through a transverter: the offset must not take the transmitter to
    // another transverter's band, nor off the transverter (both its band).
    const auto& store = anan::AnanXvtrStore::instance();
    const anan::Xvtr* xd = store.forRf(dial, m_tuningMinHz, m_tuningMaxHz);
    const anan::Xvtr* xt = store.forRf(txHz, m_tuningMinHz, m_tuningMaxHz);
    if (xd != nullptr || xt != nullptr)
        return xd == xt;
    if (fdv::FdvState::instance().callsign == QLatin1String("RZ3QS"))   // build 649
        return true;
    // The radio's own bands: the whole signal inside the band-plan segment
    // that holds the receive frequency. A dial outside every segment leaves
    // the test to txInAmateurBand().
    const auto [lo, hi] = txSpanHz(txHz);
    const auto& bands = m_txBandsHz.empty() ? allRegionTxBands() : m_txBandsHz;
    for (const auto& [bLo, bHi] : bands) {
        if (dial >= bLo - 0.5 && dial <= bHi + 0.5)
            return lo >= bLo - 0.5 && hi <= bHi + 0.5;
    }
    return true;
}

// Build 224: the radio's own CW keyer keys in the FPGA, past applyKeying.
// Its enable bit is cleared while the TX carrier is outside the amateur
// bands (P2Transport::setCwBandInhibit).
void Hl2Backend::updateCwBandInhibit()
{
    // Build 825: the TX frequency or the band plan moved -- the Odyssey-3's
    // drive ceiling (ananDriveCeiling) may have changed with it.
    if (m_ananLastDrivePercent >= 0 && m_ananPaCalApplied != ananPaCalKey())
        applyDrive(m_ananLastDrivePercent);
    if (!m_metis)
        return;
    const Receiver* txRx = rx(m_txDdc);
    const double hz = m_txWantedHz > 0.0 ? m_txWantedHz : (txRx ? txRx->sliceFreqHz : 0.0);
    const bool inhibit = !hzInAmateurBand(hz, hz);
    auto* t = static_cast<anan::P2Transport*>(m_metis);
    QMetaObject::invokeMethod(t, [t, inhibit] { t->setCwBandInhibit(inhibit); }, Qt::QueuedConnection);
}

QString Hl2Backend::transmitRefusalMessage() const
{
    // Build 264 (operator, 10.11: "transmit actually starts in refused modes
    // and outside the bands -- the TX panadapter zoom shows"): the same test
    // applyKeying() makes, asked by RadioModel BEFORE the optimistic TX state
    // (TX edge -> pan TX zoom, TX indicator, audio gate) is built. A refused
    // key then changes nothing but the message at the bottom.
    if (!m_txAllowed || m_keyed)
        return {};   // the capability gate covers !m_txAllowed; keyed = already on air
    if (ftxKeyRefused()) {   // build 383
        // Build 1165: the transmitter shared -- the manual key has the
        // priority: the mode ends its transmission and gives it back.
        const auto& fs = ftx::FtxState::instance();
        if (fs.shareTx && fs.onAir && fs.preempt)
            fs.preempt();
        return ftxKeyRefusalText();
    }
    const Receiver* txRx = rx(m_txDdc);
    const double txHz = m_txWantedHz > 0.0 ? m_txWantedHz : (txRx ? txRx->sliceFreqHz : 0.0);
    if (txHz <= 0.0 || (txInAmateurBand(txHz) && fmOffsetBandOk(txHz)))   // build 1230
        return {};
    return transmitRefusalText(txHz);
}

bool Hl2Backend::ftxKeyRefused() const
{
    const auto& st = ftx::FtxState::instance();
    // Build 387: whichever receiver transmits -- with FTX on, the transmitter
    // is the mode's alone (its receiver is made the transmitting one, and
    // the second receiver never transmits).
    // Build 395: and TUNE (the carrier for the tuner / the amplifier) -- asked
    // about (tuneAsking) or already up (m_tuning, set before its key).
    // Build 1165: with the transmitter shared (FtxState::shareTx) only while
    // the mode has borrowed it (onAir); otherwise the other receiver keys.
    if (st.shareTx)
        return st.sliceId >= 0 && st.onAir && !st.ownTx && !st.tuneAsking && !m_tuning;
    return st.sliceId >= 0 && !st.ownTx && !st.tuneAsking && !m_tuning;
}

QString Hl2Backend::ftxKeyRefusalText() const
{
    if (ftx::FtxState::instance().shareTx)   // build 1165
        return QStringLiteral("FTX was transmitting: its transmission ends and the transmitter "
                              "comes back to your receiver -- press PTT again.");
    return QStringLiteral("Transmit refused: the receiver is in the FTX mode -- "
                          "only the FTX window transmits (close it to leave the mode).");
}

// Build 378: the refusal with its REAL reason. Through a transverter the only
// reason left is "RX Only"; the band plan is named only when it was the test.
QString Hl2Backend::transmitRefusalText(double txHz) const
{
    // Build 1230: the FM repeater offset left the band of the receive frequency.
    if (!fmOffsetBandOk(txHz))
        return QStringLiteral("Transmit refused: the repeater offset (%1 kHz) puts the transmitter at "
                              "%2 MHz, outside the band of the receive frequency %3 MHz "
                              "(FM applet: Offset).")
            .arg(m_fmOffsetApplied / 1e3, 0, 'f', 1)
            .arg(txHz / 1e6, 0, 'f', 4)
            .arg(m_txWantedDialHz / 1e6, 0, 'f', 4);
    if (const anan::Xvtr* x = anan::AnanXvtrStore::instance().forRf(txHz, m_tuningMinHz, m_tuningMaxHz)) {
        if (x->rxOnly)
            return QStringLiteral("Transmit refused: transverter \"%1\" is set RX Only "
                                  "(Radio Setup, XVTR: RX Only -> Disabled).").arg(x->name);
    }
    return QStringLiteral("Transmit refused: %1 MHz is outside the amateur bands%2 "
                          "(the region: Radio Setup, TX, Transmit band limits).")
        .arg(txHz / 1e6, 0, 'f', 3)
        .arg(m_txBandsHz.empty() ? QString()
                                 : QStringLiteral(" of the band plan \"%1\"").arg(m_txBandPlanName));
}

void Hl2Backend::warnTxOutOfBand(double hz)
{
    const auto [lo, hi] = txSpanHz(hz);
    qCWarning(lcHl2).noquote() << "ANAN:" << transmitRefusalText(hz);
    qCWarning(lcHl2).noquote() << QStringLiteral("ANAN: transmit refused at %1 MHz (signal %2 .. %3 MHz): "
                                                 "outside the amateur bands of %4")
                                      .arg(hz / 1e6, 0, 'f', 6).arg(lo / 1e6, 0, 'f', 6).arg(hi / 1e6, 0, 'f', 6)
                                      .arg(m_txBandsHz.empty() ? QStringLiteral("the IARU regions")
                                                               : QStringLiteral("the band plan \"%1\"").arg(m_txBandPlanName));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_txBandWarnMs < 3000)
        return;
    m_txBandWarnMs = now;
    emit configurationWarning(transmitRefusalText(hz));
}

void Hl2Backend::setTxFrequency(double hz)
{
    // Build 470: while transmit sits on the SPLIT VFO, every path that writes
    // the TX register (a tune of the owner, a band move, calibration) writes
    // the SPLIT frequency.
    bool onSplit = false;   // build 1230: no repeater offset on top of it
    for (int o = 0; o < kSplitOwners; ++o) {
        const SplitVfo& sp = m_splits[static_cast<std::size_t>(o)];
        if (sp.on && sp.tx && m_txDdc == ddcForSlice(o)) {
            hz = sp.freqHz;
            onSplit = true;
        }
    }
    ananUnkeyEvent(QStringLiteral("setTxFrequency %1 Hz").arg(hz, 0, 'f', 0));
    if (!m_metis || hz <= 0.0)
        return;
    // Scaled like every RX NCO, and for a reason worth stating: the gateware
    // derives BOTH oscillators from one freqcomp (radio.v assigns tx_phase0 and
    // rx_phase[] from the same value), so a calibration that corrected receive
    // and not transmit would put the operator's signal where they used to hear
    // themselves — off frequency by the full error, on the air.
    //
    // TX is single-stage: there is no software shift behind this the way there
    // is on receive, so the 1 Hz register granularity is the floor here. At
    // 10 ppm on 28 MHz that is a 280 Hz error corrected to under 1 Hz.
    //
    // XIT lands here and ONLY here: every caller passes the transmit receiver's
    // dial, so that receiver's XIT reaches the TX register on every path that
    // writes it (tune, TX slice move, reconnect, calibration) and never the
    // receive side.
    const Receiver* txRx = rx(m_txDdc);
    const int xitHz = (txRx && txRx->xitOn) ? txRx->xitHz : 0;
    // ANAN fork build 1230 (the FM applet): in FM the repeater offset, like
    // XIT, on the transmitter only -- not on SPLIT, whose frequency is the
    // transmitter's already. fmOffsetBandOk() keeps it in the band.
    const bool fmMode = txRx && (txRx->mode.compare(QLatin1String("FM"), Qt::CaseInsensitive) == 0
                                 || txRx->mode.compare(QLatin1String("NFM"), Qt::CaseInsensitive) == 0);
    m_fmOffsetApplied = (fmMode && !onSplit) ? m_fmOffsetHz : 0.0;
    double txHz = hz + xitHz + m_fmOffsetApplied;
    // XIT can take the command through zero behind the dial guard, and
    // ncoCommandHz() maps that to DC. Skipping the write is no better: the
    // register keeps its last value, possibly another band. Hold the dial.
    if (txHz <= 0.0) {
        qCWarning(lcHl2) << "HL2: XIT" << xitHz << "Hz would put TX at" << txHz
                         << "Hz from a dial of" << hz
                         << "Hz; TX register holds the dial, XIT not applied";
        txHz = hz;
        m_fmOffsetApplied = 0.0;   // build 1230
    }
    m_txWantedHz = txHz;
    m_txWantedDialHz = hz;
    updateCwBandInhibit();
    // ANAN fork build 1125 (operator, 20.12): the PA protection's hold is the
    // band's -- another band is another antenna / filter.
    {
        const QString band = hl2::bandKeyForHz(txHz);
        if (band != m_paProtBandKey) {
            const bool first = m_paProtBandKey.isEmpty();
            m_paProtBandKey = band;
            if (!first)
                paProtectRelease("transmit band changed");
        }
    }
    // Build 637: through a transverter set Disable PA the drive goes to the
    // XVTR port (Thetis: SetXVTREnable(1) + DisablePA(1) for tx_xvtr_index).
    {
        const anan::Xvtr* x = anan::AnanXvtrStore::instance().forRf(txHz, m_tuningMinHz, m_tuningMaxHz);
        const int xvtrTx = (x && x->disablePa) ? 1 : 0;
        if (xvtrTx != m_ananXvtrTxPushed) {
            m_ananXvtrTxPushed = xvtrTx;
            qCInfo(lcHl2).noquote() << "ANAN: transmit through"
                                    << (xvtrTx ? QStringLiteral("the XVTR port (transverter \"%1\", PA disabled)")
                                                     .arg(x->name)
                                               : QStringLiteral("the PA"));
            QMetaObject::invokeMethod(m_metis, "setXvtrTx", Qt::QueuedConnection, Q_ARG(bool, xvtrTx != 0));
        }
    }
    // Build 223: while transmitting, a move outside the amateur bands is not
    // followed -- the carrier stays where it was, inside the band. Written on
    // unkey (applyKeying), so the register never keeps a stale frequency.
    if (m_keyed && (!txInAmateurBand(txHz) || !fmOffsetBandOk(txHz))) {   // build 1230
        warnTxOutOfBand(txHz);
        return;
    }
    m_txTrueHz = txHz;
    // ANAN fork build 1109: in RTTY the receiver's frequency is the mark
    // (build 1104); the modulator sends the mark as a kMarkAudioHz tone above
    // the carrier (RttyTx), so the carrier goes that much lower.
    double carrierHz = txHz;
    if (txRx && txRx->mode.compare(QLatin1String("RTTY"), Qt::CaseInsensitive) == 0)
        carrierHz = txHz - RttyTx::kMarkAudioHz;
    QMetaObject::invokeMethod(m_metis, "setTxFrequencyHz", Qt::QueuedConnection,
        Q_ARG(std::uint32_t, ncoCommandHz(carrierHz)));
    // Build 367: through a transverter the PA works on the IF -- its band's
    // delay, as the filters and the PA calibration already take the IF.
    if (m_ps)   // PureSignal: the band's amp delay
        m_ps->setTxFrequency(txHz - xvtrOffsetHz(txHz));
}

// ANAN fork build 317: RF - IF of the transverter that carries `rfHz`, 0 for
// the radio's own coverage (AnanXvtr.h). Everything above the registers stays
// RF -- the slice, the pan, the spectrum's axis, the band memories; only what
// the radio is told (NCOs, TX, band filters) is the IF.
double Hl2Backend::xvtrOffsetHz(double rfHz) const noexcept
{
    const anan::Xvtr* x = anan::AnanXvtrStore::instance().forRf(rfHz, m_tuningMinHz, m_tuningMaxHz);
    return x ? anan::AnanXvtrStore::offsetHz(*x) : 0.0;
}

std::uint32_t Hl2Backend::ncoCommandHz(double trueHz) const noexcept
{
    // Build 317: on a transverter band the register gets the IF.
    return Hl2FreqCal::ncoCommandHz(trueHz - xvtrOffsetHz(trueHz), m_freqCalScale);
}

double Hl2Backend::dspShiftHz(double sliceTrueHz, double ncoTrueHz) const noexcept
{
    // Build 317: the slice in the NCO's IF terms, so the shift stays slice -
    // NCO (the transverter's offset cancels).
    return Hl2FreqCal::dspShiftHz(sliceTrueHz - xvtrOffsetHz(ncoTrueHz), ncoCommandHz(ncoTrueHz),
                                  m_freqCalScale);
}

double Hl2Backend::cwBfoHz(const QString& mode) const noexcept
{
    return cwBfoOffsetHz(mode, m_cwPitchHz);
}

std::pair<double, double> Hl2Backend::dspFilterHz(const Receiver& r) const noexcept
{
    const double bfo = cwBfoHz(r.mode);
    return {static_cast<double>(r.filterLowHz) + bfo,
            static_cast<double>(r.filterHighHz) + bfo};
}

double Hl2Backend::rxShiftHz(const Receiver& r) const noexcept
{
    // MicronSDR branch, build 925: RX0 is tuned to where the receiver listens
    // (the slice and its RIT), so the slice is already at 0 Hz -- only the CW
    // pitch remains. Every shift push comes through here, so RX0 follows from
    // here too (receiver 1; change-gated).
    if (m_micron.load(std::memory_order_relaxed)) {
        if (!m_rx.empty() && &r == &m_rx[0] && m_metis) {
            const std::uint32_t hz = ncoCommandHz(rxTunedHz(r));
            if (hz != m_micronRx0SentHz) {
                m_micronRx0SentHz = hz;
                QMetaObject::invokeMethod(m_metis, "setMicronRx0Hz", Qt::QueuedConnection,
                                          Q_ARG(std::uint32_t, hz));
            }
        }
        return -cwBfoHz(r.mode);
    }
    // Minus the BFO: the shift names the RF frequency the detector treats as
    // zero (dspShiftHz's contract), so lowering it by the pitch lifts the
    // marker onto the pitch. Not scaled by the frequency calibration: this is
    // an audio offset, not an RF frequency.
    return dspShiftHz(rxTunedHz(r), r.ncoHz) - cwBfoHz(r.mode);
}

double Hl2Backend::rxTunedHz(const Receiver& r) const noexcept
{
    // Every receiver has its own NCO, so each carries its own RIT, as a Flex
    // slice does. Added before dspShiftHz() so it stays in the TRUE-RF domain
    // the frequency calibration already corrects.
    return r.sliceFreqHz + (r.ritOn ? r.ritHz : 0);
}

void Hl2Backend::retuneReceiver(int ddc)
{
    // The same re-run setPanSampleRate() uses: re-centres the NCO only if the
    // receive frequency left the window, re-pushes the shift, re-emits state.
    const Hl2ReceiverIds* ids = m_ids.byDdc(ddc);
    const Receiver* r = rx(ddc);
    if (ids && r) {
        setSliceFrequency(ids->uiNumber, r->sliceFreqHz);
    }
}

int Hl2Backend::clampRitXit(const char* what, int hz)
{
    const int clamped = std::clamp(hz, -kRitXitMaxHz, kRitXitMaxHz);
    if (clamped != hz) {
        qCWarning(lcHl2) << "HL2:" << what << "offset" << hz << "Hz clamped to" << clamped
                         << "Hz (limit +/-" << kRitXitMaxHz << "Hz)";
    }
    return clamped;
}

void Hl2Backend::logRitXit(const char* what, int ddc, bool on, int hz) const
{
    const Hl2ReceiverIds* ids = m_ids.byDdc(ddc);
    qCInfo(lcHl2) << "HL2:" << what << (on ? "on," : "off,") << "offset" << hz
                  << "Hz on receiver DDC" << ddc << "slice" << (ids ? ids->uiNumber : -1)
                  << (ddc == m_txDdc ? "(transmit)" : "(receive only)");
}

void Hl2Backend::setCwPitch(int hz)
{
    // TransmitModel's own range. Clamped again rather than trusted: this is a
    // seam, and a pitch of 0 would silently turn CW back into the
    // marker-on-DC geometry this whole path exists to remove.
    hz = std::clamp(hz, 100, 6000);
    if (hz == m_cwPitchHz)
        return;
    m_cwPitchHz = hz;

    // Re-push every CW receiver. The pitch moves the BFO, and the BFO is baked
    // into BOTH the shift and the demodulator's passband, so a pitch change
    // that only re-sent one of them would leave the filter and the detector
    // disagreeing — the operator would hear the tone move and the signal fade.
    //
    // The operator's own cuts are untouched: they are carrier-relative, so a
    // 500 Hz filter stays a 500 Hz filter centred on the marker whatever the
    // pitch is. That is the point of keeping the two domains apart.
    for (Receiver& r : m_rx) {
        // The APF centre follows the pitch on EVERY receiver, before the CW
        // test below: Hl2RxDsp holds the centre outside CW and setSliceMode
        // does not re-send it, so a receiver skipped here would re-enter CW
        // with its peak on the old pitch.
        pushApf(r);
        if (!r.dsp || cwBfoHz(r.mode) == 0.0)
            continue;
        const auto [lo, hi] = dspFilterHz(r);
        QMetaObject::invokeMethod(r.dsp, "setShift", Qt::QueuedConnection,
            Q_ARG(double, rxShiftHz(r)));
        QMetaObject::invokeMethod(r.dsp, "setFilter", Qt::QueuedConnection,
            Q_ARG(double, lo), Q_ARG(double, hi));
    }
}

void Hl2Backend::repushAllFrequencies()
{
    ananUnkeyEvent(QStringLiteral("repushAllFrequencies"));
    if (!m_metis)
        return;
    for (const auto& s : m_ids.all()) {
        const Receiver* r = rx(s.ddcIndex);
        if (!r)
            continue;
        QMetaObject::invokeMethod(m_metis, "setRxFrequencyHz", Qt::QueuedConnection,
            Q_ARG(int, s.ddcIndex),
            Q_ARG(std::uint32_t, ncoCommandHz(r->ncoHz)));
        if (r->dsp)
            QMetaObject::invokeMethod(r->dsp, "setShift", Qt::QueuedConnection,
                Q_ARG(double, rxShiftHz(*r)));
    }
    // The transmit oscillator does not follow a receiver on its own — it is a
    // separate register that only setTxFrequency() writes. Omitting it here
    // would leave transmit on the OLD calibration until the next tune, which is
    // exactly the window an operator calibrating before a contest would key in.
    if (const Receiver* txRx = rx(m_txDdc); txRx && txRx->sliceFreqHz > 0.0)
        setTxFrequency(txRx->sliceFreqHz);
}

void Hl2Backend::ananPushCodecMix()
{
    CodecMixParams p;
    // ANAN-100D port (operator: "a loud click in the radio speaker keying
    // from the mic"): the mixer used to stop at the TX mute and MON to start
    // feeding the codec from the GUI thread -- two producers handing over
    // with a gap (the speaker diag showed ~60 packets, 80 ms, missing per
    // over), so the radio's codec FIFO ran dry at an uneven moment and
    // clicked. It now runs through the mute (the muted receivers deliver
    // silence on the radio's clock) and MON is mixed into it (m_monFifo).
    p.active = m_metis && m_hw.hasLocalCodec()
               && fdv::FdvState::instance().sliceId < 0;
    // Build 567 (operator, 21.11: "NR2 does not work on the radio's speaker
    // -- switch it"): on by default. It was off since 01.11 because the
    // audio reached AudioEngine through the GUI thread; since build 374 it
    // goes there on the audio thread ("AnanAudioThread").
    p.aetherRx = AppSettings::instance().value(QStringLiteral("AnanCodecAetherRx"), QStringLiteral("True"))
                     .toString() == QLatin1String("True");
    if (p.active) {
        // Same law as forwardSpeakerAudioToCodec().
        p.law = true;
        p.gain = m_hw.speakerLevelPercent > 0
            ? std::pow(10.0f, (-10.0f + 0.4f * static_cast<float>(m_hw.speakerLevelPercent)
                               + static_cast<float>(m_codecCompDb)) / 20.0f)
            : 0.0f;
        for (std::size_t i = 0; i < m_rx.size() && i < static_cast<std::size_t>(kCodecMixMax); ++i) {
            const Receiver& r = m_rx[i];
            if (!r.dsp || r.audioMuted || r.txMuted || static_cast<int>(i) == m_ftxDdc)   // build 380; 881
                continue;
            const float g = r.audioGain;
            const int pan = r.audioPanPercent;
            p.dsp[i] = r.dsp;
            p.lw[i] = g * (pan <= kAudioPanCentre ? 1.0f
                                                   : static_cast<float>(100 - pan) / kAudioPanCentre);
            p.rw[i] = g * (pan >= kAudioPanCentre ? 1.0f
                                                   : static_cast<float>(pan) / kAudioPanCentre);
        }
        // Build 513: the sub receivers, with their own fader and balance.
        for (int o = 0; o < kSplitOwners && kCodecMixMax + o < kCodecMixSlots; ++o) {
            const SplitVfo* sp = nullptr;
            const Receiver* owner = subInMix(o, &sp);
            if (!owner)
                continue;
            const auto slot = static_cast<std::size_t>(kCodecMixMax + o);
            const float g = sp->gain;
            const int pan = sp->panPercent;
            p.dsp[slot] = owner->dsp;
            p.lw[slot] = g * (pan <= kAudioPanCentre ? 1.0f
                                                      : static_cast<float>(100 - pan) / kAudioPanCentre);
            p.rw[slot] = g * (pan >= kAudioPanCentre ? 1.0f
                                                      : static_cast<float>(pan) / kAudioPanCentre);
        }
    }
    m_codecIoMixActive = p.active;
    // Build 375: the direct feed's conditions for the audio thread
    // (codecForwardAudioThread): a codec, and this mixer not doing the job.
    m_codecFwdGainIo.store(codecSpeakerGain(), std::memory_order_relaxed);
    m_codecFwdActiveIo.store(m_metis && m_hw.hasLocalCodec() && !p.active, std::memory_order_relaxed);
    // The codec plays AudioEngine's post-AetherRX output when it has one.
    anan::AnanCodecFeed::instance().setWanted(p.active && p.aetherRx);
    std::lock_guard<std::mutex> lock(m_codecMixMutex);
    m_codecMixParams = p;
}

void Hl2Backend::ananIoCodecAudio(const void* dsp, const std::vector<float>& pcm, bool sub)
{
    // I/O thread (Hl2RxDsp::audioReady, DirectConnection). Touches only the
    // m_io* members, the parameter snapshot and P2Transport, which lives here.
    CodecMixParams p;
    {
        std::lock_guard<std::mutex> lock(m_codecMixMutex);
        p = m_codecMixParams;
    }
    if (!p.active) {
        if (m_ioWasActive) {
            for (auto& q : m_ioMixQ)
                q.clear();
            m_ioSpkHold.clear();
            m_ioHavePrev = false;
            m_ioWasActive = false;
        }
        return;
    }
    m_ioWasActive = true;
    int idx = -1;
    // Build 513: a receiver's block is looked up among the receivers, a sub
    // receiver's among the sub slots (the same chain is the key of both).
    for (int i = sub ? kCodecMixMax : 0; i < (sub ? kCodecMixSlots : kCodecMixMax); ++i)
        if (dsp && p.dsp[static_cast<std::size_t>(i)] == dsp)
            idx = i;
    if (idx < 0 || pcm.size() < 2)
        return;
    auto& q = m_ioMixQ[static_cast<std::size_t>(idx)];
    q.insert(q.end(), pcm.begin(), pcm.end() - static_cast<std::ptrdiff_t>(pcm.size() & 1));
    if (sub) {
        // Only queued: its receiver's block, which follows it, makes the mix.
        constexpr std::size_t kSubCap = 19200;   // samples (400 ms)
        if (q.size() > kSubCap)
            q.erase(q.begin(), q.begin() + static_cast<std::ptrdiff_t>((q.size() - kSubCap + 1) & ~std::size_t{1}));
        return;
    }

    // Mix what every contributor can supply (they share the radio's clock);
    // a stalled one is mixed as silence past ~100 ms, as in mixReceiverAudio().
    constexpr std::size_t kStarve = 4800;   // samples (2400 frames, 100 ms)
    std::size_t n = std::numeric_limits<std::size_t>::max();
    std::size_t deepest = 0;
    for (int i = 0; i < kCodecMixMax; ++i) {
        if (!p.dsp[static_cast<std::size_t>(i)])
            continue;
        n = std::min(n, m_ioMixQ[static_cast<std::size_t>(i)].size());
        deepest = std::max(deepest, m_ioMixQ[static_cast<std::size_t>(i)].size());
    }
    if (n == std::numeric_limits<std::size_t>::max())
        return;
    if (n == 0) {
        if (deepest < kStarve)
            return;
        n = deepest - kStarve;
    }
    n &= ~std::size_t{1};
    if (n == 0)
        return;
    m_ioMixOut.assign(n, 0.0f);
    // Build 513: every slot -- the sub receivers too, with what they have
    // (they did not take part in n above).
    for (int i = 0; i < kCodecMixSlots; ++i) {
        const auto ui = static_cast<std::size_t>(i);
        if (!p.dsp[ui])
            continue;
        auto& src = m_ioMixQ[ui];
        const std::size_t take = std::min(n, src.size()) & ~std::size_t{1};
        for (std::size_t k = 0; k + 1 < take; k += 2) {
            m_ioMixOut[k] += src[k] * p.lw[ui];
            m_ioMixOut[k + 1] += src[k + 1] * p.rw[ui];
        }
        src.erase(src.begin(), src.begin() + static_cast<std::ptrdiff_t>(take));
    }
    // Queues of receivers no longer in the mix must not grow.
    for (int i = 0; i < kCodecMixSlots; ++i)
        if (!p.dsp[static_cast<std::size_t>(i)])
            m_ioMixQ[static_cast<std::size_t>(i)].clear();
    // ANAN-100D port: MON (ananMonitorTx) rides on this stream, both on the
    // radio's clock; a short MON FIFO simply plays as silence.
    m_ioMonOut.assign(n / 2, 0.0f);
    {
        std::lock_guard<std::mutex> lock(m_codecMixMutex);
        // MON arrives in TXA blocks (21 ms) on the PC's clock: start playing
        // only with 40 ms in hand, and re-prime when it runs dry, so the
        // blocks do not alternate with gaps (crackle).
        if (!m_monPrimed && m_monFifo.size() >= 960)
            m_monPrimed = true;
        if (m_monPrimed && m_monFifo.size() < n / 2) {
            m_monPrimed = false;
            ++m_monCodecUnprimes;   // build 971
        }
        const std::size_t monFrames = m_monPrimed ? std::min(n / 2, m_monFifo.size()) : 0;
        for (std::size_t f = 0; f < monFrames; ++f) {
            m_ioMonOut[f] = m_monFifo.front();
            m_monCodecPk = std::max(m_monCodecPk, std::abs(m_ioMonOut[f]));
            m_monFifo.pop_front();
        }
        // Build 971: diagnostics (logged at the unkey).
        if (m_monGainIo.load(std::memory_order_relaxed) > 0.0f
            && m_keyedIo.load(std::memory_order_relaxed)) {
            m_monCodecPlayed += monFrames;
            if (monFrames == 0)
                ++m_monCodecStarved;
        }
    }
    // ANAN fork build 1244: the Recorder's Listen -- the receivers held on
    // this path as well (their raw mix zeroed here, the feed below), the
    // recording added as it is, primed like MON.
    const bool previewHeld = m_previewHoldIo.load(std::memory_order_relaxed);
    if (previewHeld) {
        std::fill(m_ioMixOut.begin(), m_ioMixOut.end(), 0.0f);
        std::lock_guard<std::mutex> lock(m_codecMixMutex);
        if (!m_previewPrimed && m_previewFifo.size() >= 960)
            m_previewPrimed = true;
        if (m_previewPrimed) {
            const std::size_t pf = std::min(n / 2, m_previewFifo.size());
            for (std::size_t f = 0; f < pf; ++f) {
                m_ioMonOut[f] += m_previewFifo.front();
                m_previewFifo.pop_front();
            }
            if (m_previewFifo.empty())
                m_previewPrimed = false;
        }
    }
    // Speaker capture (diagnostics): receivers (left channel) and MON
    // (right), at the codec gain, BEFORE the blank below.
    spkCapture(p.gain);
    if (m_ioRxBlank > 0) {
        const std::size_t b = std::min(m_ioRxBlank, n);
        std::fill(m_ioMixOut.begin(), m_ioMixOut.begin() + static_cast<std::ptrdiff_t>(b), 0.0f);
        m_ioRxBlank -= b;
    }
    for (std::size_t f = 0; f < n / 2; ++f) {
        m_ioMixOut[2 * f] += m_ioMonOut[f];
        m_ioMixOut[2 * f + 1] += m_ioMonOut[f];
    }

    // ANAN-100D port (operator, 31.10): the codec can play the same audio as
    // the PC speaker -- AudioEngine's output after the whole AetherRX chain
    // (AnanCodecFeed), taken here on the radio's clock, MON added.
    // "AnanCodecAetherRx" (on by default since build 567) turns it off; the
    // raw receiver mix below then plays -- and also whenever AudioEngine
    // delivers nothing (PC audio disabled).
    // ANAN fork build 594 (operator, 21.11: "after going to receive there is
    // sound for a short time, then a small pause without sound, and then
    // sound for good -- in all modes, with noise reduction and without").
    // OUR ERROR since build 567 made this feed the default: through an over
    // AudioEngine gets nothing (the mix holds a gap), so 300 ms in the feed
    // stopped being "live" and the radio speaker fell back to the raw mix
    // below; at the unkey that raw mix played the receiver at once (the short
    // sound), then the feed came back, had to prime 100 ms (the pause) and
    // played on. Once the feed is in use it stays in use while the receive
    // audio is held and for 1.5 s after (its underrun is silence and primes
    // again); only a feed that does not come back falls back to the raw mix.
    auto& feed = anan::AnanCodecFeed::instance();
    const long long nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const bool overWindow = m_codecRxHeld.load(std::memory_order_relaxed)
        || nowMs - m_codecRxReleaseMs.load(std::memory_order_relaxed) < 1500;
    const bool useFeed = p.aetherRx && (feed.live() || (m_ioFeedUsed && overWindow));
    m_ioFeedUsed = useFeed;
    // ANAN fork build 971 (operator, 03.12: MON on the radio's speaker comes
    // and goes during the over). MON reached the codec TWICE here: straight
    // from the transmit thread (m_ioMonOut, the radio's clock) and once more
    // inside the AetherRX feed -- the computer's loudspeaker copy of it
    // (Hl2AudioMixer::passthrough) goes through AudioEngine, whose output is
    // this feed, tens of ms later and with the feed's own priming and
    // underruns. Two copies of one voice a varying delay apart comb-filter
    // each other. While keyed with MON on and no receiver kept audible on the
    // over, the feed carries only silence or that second copy: the codec
    // plays MON alone, from m_ioMonOut.
    const bool monWantedNow = m_monGainIo.load(std::memory_order_relaxed) > 0.0f
                              && m_keyedIo.load(std::memory_order_relaxed);
    const bool monAlone = monWantedNow && !m_rxAudibleOnTxIo.load(std::memory_order_relaxed);
    if (monWantedNow) {
        std::lock_guard<std::mutex> lock(m_codecMixMutex);
        ++(useFeed ? m_monCodecFeedBlocks : m_monCodecRawBlocks);
    }
    if (useFeed) {
        const std::size_t frames24 = n / 2;
        const std::size_t frames48 = frames24 * 2;
        m_ioProcOut.resize(frames48 * 2);
        feed.take(m_ioProcOut.data(), frames48);
        if (monAlone || previewHeld)   // build 1244: the Listen alone
            std::fill(m_ioProcOut.begin(), m_ioProcOut.end(), 0.0f);   // build 971
        // ANAN fork build 1173: a receiver kept audible on the over -- the
        // feed (the computer's loudspeaker stream) carries MON already
        // (Hl2AudioMixer adds it to the mix): not a second copy here, some
        // tens of ms apart (the comb of build 971).
        const bool monInFeed = monWantedNow && !monAlone && !previewHeld;
        float monPrev = m_ioMonPrev;
        for (std::size_t f = 0; f < frames24; ++f) {
            const float mon = monInFeed ? 0.0f : m_ioMonOut[f];
            const float mid = 0.5f * (monPrev + mon);
            m_ioProcOut[4 * f] += mid;
            m_ioProcOut[4 * f + 1] += mid;
            m_ioProcOut[4 * f + 2] += mon;
            m_ioProcOut[4 * f + 3] += mon;
            monPrev = mon;
        }
        m_ioMonPrev = monPrev;
        const float g = p.gain;
        std::vector<std::int16_t> pout(frames48 * 2);
        for (std::size_t i = 0; i < pout.size(); ++i) {
            float v = std::clamp(m_ioProcOut[i], -kMixCeiling, kMixCeiling) * g;
            if (!std::isfinite(v)) {
                pout[i] = 0;
                continue;
            }
            constexpr float kKnee = 0.7f;
            const float a = std::abs(v);
            if (a > kKnee)
                v = std::copysign(kKnee + (1.0f - kKnee) * std::tanh((a - kKnee) / (1.0f - kKnee)), v);
            pout[i] = static_cast<std::int16_t>(std::clamp(v, -1.0f, 1.0f) * 32767.0f);
        }
        // No 80 ms hold on this path: the feed's own FIFO (and the press
        // hook's blank of it) covers the PTT contact. A hold left from the
        // raw path goes first.
        if (!m_ioSpkHold.empty()) {
            pout.insert(pout.begin(), m_ioSpkHold.begin(), m_ioSpkHold.end());
            m_ioSpkHold.clear();
        }
        m_ioHavePrev = false;
        static_cast<anan::P2Transport*>(m_metis)->submitSpeakerAudio(
            QByteArray(reinterpret_cast<const char*>(pout.data()),
                       static_cast<qsizetype>(pout.size() * sizeof(std::int16_t))));
        return;
    }

    // 24 -> 48 kHz (midpoint interpolation), gain, soft knee, int16.
    const std::size_t frames = n / 2;
    std::vector<std::int16_t> out;
    out.reserve(frames * 4);
    const float gain = p.gain;
    const auto toI16 = [gain](float v) -> std::int16_t {
        v *= gain;
        if (!std::isfinite(v))
            return 0;
        constexpr float kKnee = 0.7f;
        const float a = std::abs(v);
        if (a > kKnee)
            v = std::copysign(kKnee + (1.0f - kKnee) * std::tanh((a - kKnee) / (1.0f - kKnee)), v);
        v = std::clamp(v, -1.0f, 1.0f);
        return static_cast<std::int16_t>(v * 32767.0f);
    };
    float prevL = m_ioHavePrev ? m_ioLastL : m_ioMixOut[0];
    float prevR = m_ioHavePrev ? m_ioLastR : m_ioMixOut[1];
    for (std::size_t f = 0; f < frames; ++f) {
        const float l = std::clamp(m_ioMixOut[2 * f], -kMixCeiling, kMixCeiling);
        const float r = std::clamp(m_ioMixOut[2 * f + 1], -kMixCeiling, kMixCeiling);
        out.push_back(toI16(0.5f * (prevL + l)));
        out.push_back(toI16(0.5f * (prevR + r)));
        out.push_back(toI16(l));
        out.push_back(toI16(r));
        prevL = l;
        prevR = r;
    }
    m_ioLastL = prevL;
    m_ioLastR = prevR;
    m_ioHavePrev = true;
    // ANAN-100D port (31.10, click): the radio-speaker stream is held 80 ms
    // here before it is sent. The radio's PTT contact disturbs the receive
    // audio (a low-frequency step ringing at the RX filter's 100 Hz edge,
    // txcap-spk.wav) some 25 ms BEFORE the radio's status reports the PTT
    // (its debounce), so a blank that starts at the status was too late for
    // it. With the hold, the press hook (setRadioPttPressHook) zeroes the last
    // 80 ms that have not left yet.
    constexpr std::size_t kHold = 2 * 3840;   // 80 ms, 48 kHz stereo
    m_ioSpkHold.insert(m_ioSpkHold.end(), out.begin(), out.end());
    if (m_ioSpkHold.size() <= kHold)
        return;
    const std::size_t send = (m_ioSpkHold.size() - kHold) & ~std::size_t{1};
    out.assign(m_ioSpkHold.begin(), m_ioSpkHold.begin() + static_cast<std::ptrdiff_t>(send));
    m_ioSpkHold.erase(m_ioSpkHold.begin(), m_ioSpkHold.begin() + static_cast<std::ptrdiff_t>(send));
    // P2Transport lives on this thread: a direct call, sent at once.
    static_cast<anan::P2Transport*>(m_metis)->submitSpeakerAudio(
        QByteArray(reinterpret_cast<const char*>(out.data()),
                   static_cast<qsizetype>(out.size() * sizeof(std::int16_t))));
}

void Hl2Backend::applyCodecProcessor(bool on, int level)
{
    if (!m_codecComp)
        return;
    // Same NOR / DX / DX+ presets as MainWindow::applySpeechProcessorToClientComp
    // gives the computer microphone, so PROC sounds alike from either mic.
    struct Preset { float thresholdDb; float ratio; float makeupDb; };
    static constexpr Preset kPresets[3] = {
        { -18.0f, 2.5f,  4.0f },   // NOR
        { -24.0f, 4.0f,  8.0f },   // DX
        { -30.0f, 6.0f, 12.0f },   // DX+
    };
    m_codecProcOn = on;
    m_codecProcLevel = std::clamp(level, 0, 2);
    // ANAN-100D port (31.10, measured on the operator's own recorded voice
    // through the real ALC + TXA chain): without compression the loudest
    // 100 ms of SSB voice reached only -14 dBFS (TUNE = 0 dBFS) -- 3..5 W
    // from a 100 W radio. WDSP's TXA compressor (Thetis "COMP": soft clip
    // plus the bp1 clean-up filter) at 10 / 15 / 20 dB gave -7 / -4.5 / -2.5
    // dBFS. PROC on the radio microphone is that compressor now; the
    // ClientComp below stays off for it, so the mic is not compressed twice.
    pushTxCompressor();
    const Preset& p = kPresets[std::clamp(level, 0, 2)];
    m_codecComp->setThresholdDb(p.thresholdDb);
    m_codecComp->setRatio(p.ratio);
    m_codecComp->setMakeupDb(p.makeupDb);
    m_codecComp->setAttackMs(5.0f);
    m_codecComp->setReleaseMs(120.0f);
    m_codecComp->setKneeDb(6.0f);
    if (m_codecComp->isEnabled())
        m_codecComp->setEnabled(false);   // TXA's compressor does PROC (above)
    // ANAN fork build 719 (operator, 25.11: "a simple compressor for the
    // microphone, used by PROC, so that this is separated too; the settings as
    // close as possible to the three presets"). Until now PROC wrote these
    // presets into the Aether strip's compressor (MainWindow, builds 688 / 696);
    // now PROC has a compressor of its own -- the same ClientComp, the same
    // presets, attack, release and knee, its limiter at -1 dBFS -- on the
    // computer microphone where the strip's one sat (ahead of MIC gain), and
    // the Aether compressor is left to the operator (mutually exclusive with
    // PROC, MainWindow). The radio microphone keeps PROC = the TXA compressor.
    if (m_procComp) {
        m_procComp->setThresholdDb(p.thresholdDb);
        m_procComp->setRatio(p.ratio);
        m_procComp->setMakeupDb(p.makeupDb);
        m_procComp->setAttackMs(5.0f);
        m_procComp->setReleaseMs(120.0f);
        m_procComp->setKneeDb(6.0f);
        m_procComp->setEnabled(on);
    }
    qInfo() << "Hl2Backend: codec-mic PROC" << (on ? "on" : "off") << "level" << level;
}

// Build 343: the microphone's speech processing ahead of the FreeDV encoder.
// In SSB the TXA compressor and leveler do this after the microphone; in
// FreeDV they are off (the modem signal passes there), so the same job is done
// here, on the speech: the PROC compressor (NOR / DX / DX+ as chosen, NOR with
// PROC off) and its brick-wall limiter at -1 dBFS, so the vocoder gets level
// speech that cannot clip.
void Hl2Backend::fdvSpeechProcess(std::vector<float>& mono)
{
    if (!m_codecComp || mono.empty())
        return;
    if (!m_fdvSpeechPrimed) {
        m_fdvSpeechPrimed = true;
        m_codecComp->setLimiterEnabled(true);
        m_codecComp->setLimiterCeilingDb(-1.0f);
        m_codecComp->reset();
    }
    if (!m_codecComp->isEnabled())
        m_codecComp->setEnabled(true);
    m_codecComp->process(mono.data(), static_cast<int>(mono.size()), 1);
    for (float& v : mono)
        v = std::clamp(v, -1.0f, 1.0f);
}

// ANAN fork build 719: PROC's compressor on the computer microphone, at the
// level the Aether strip's compressor saw it (before MIC gain, which
// Hl2TxDsp applies). Its gain reduction feeds the compression gauge
// (TX:COMPPEAK, a positive amount in dB) every 50 ms while PROC is on;
// MainWindow publishes the Aether compressor's when that one is on.
void Hl2Backend::procCompProcess(std::vector<float>& mono)
{
    if (!m_procComp || mono.empty())
        return;
    if (m_procCompResetIo.exchange(false, std::memory_order_acq_rel))
        m_procComp->reset();
    if (!m_procComp->isEnabled()) {
        m_procCompMeterSamples = 0;
        return;
    }
    m_procComp->process(mono.data(), static_cast<int>(mono.size()), 1);
    m_procCompMeterSamples += mono.size();
    if (m_procCompMeterSamples >= 1200) {   // 50 ms at 24 kHz
        m_procCompMeterSamples = 0;
        const double reduction =
            std::clamp(-static_cast<double>(m_procComp->gainReductionDb()), 0.0, 25.0);
        emit meterUpdate(QStringLiteral("TX:COMPPEAK"), reduction);   // queued to the receivers
    }
}

// ANAN fork build 350 (operator, 13.11: "how do I see the microphone level in
// FDV now? ALC always shows maximum. Replace ALC by MOD: the microphone level
// at the encoder's input against the full scale of that input"). `mono` is
// what the encoder is about to get -- after MIC gain and the speech
// compressor; 0 dBFS is the full scale of its input. Published as TX:ALC
// (the gauge is relabelled MOD by the GUI while FreeDV is on), the peak of
// each 40 ms.
void Hl2Backend::fdvPublishMod(const std::vector<float>& mono)
{
    for (float v : mono)
        m_fdvModPeak = std::max(m_fdvModPeak, std::abs(v));
    if (m_fdvModClock.isValid() && m_fdvModClock.elapsed() < 40)
        return;
    m_fdvModClock.start();
    const float dbfs = m_fdvModPeak > 1e-7f ? 20.0f * std::log10(m_fdvModPeak) : -140.0f;
    m_fdvModPeak = 0.0f;
    if (m_keyedIo.load(std::memory_order_relaxed))
        emit meterUpdate(QStringLiteral("TX:ALC"), dbfs);   // any thread: queued to the receivers
}

void Hl2Backend::pushTxCompressor()
{
    // Radio microphone only (the computer microphone has the app's own TX
    // chain and PROC). The TXA compressor always runs on it (the "ALC" the
    // operator expects from a radio, 31.10: "there should be at least ALC,
    // the compressor optional for heavy compression"). First measured on the operator's
    // recording (MIC +19 dB with 20dB on), loudest 100 ms / mean dBFS:
    // none -6.8 / -15.0, 6 dB -3.4 / -10.8, 12 dB -2.0 / -7.6, 15 dB -2.4 / -7.5.
    //
    // 31.10, operator: "a steady 'aaaa' must hold the ALC gauge at its
    // ceiling". The trace showed the voice itself sagging 3..5 dB in 2 s
    // (raw mic rms -28 -> -32 dBFS) and the IQ following it (-8 -> -13). On
    // the bench with that recording: 6 dB compression -> IQ mean per 250 ms
    // -8..-17; 12 dB compression + the TXA leveler (+10 dB, 500 ms) ->
    // -5..-8, flat. So the leveler is always on for the radio mic, and the
    // compression without PROC is 10 dB; PROC NOR / DX / DX+ = 14 / 17 / 20.
    static constexpr double kGainDb[3] = {14.0, 17.0, 20.0};
    // 06.11: one chain for both microphones -- the same compression and
    // leveler for PC and CDC; none for the TEST two-tone.
    // Build 343: nor for FreeDV on the transmitting receiver -- what reaches
    // TXA then is the modem signal, not speech (MicronSDR: txFdv).
    // Build 391: nor for the FTX mode (constant-envelope tones, full scale).
    // Build 1109: nor for RTTY (RttyTx, constant envelope).
    // Build 1165: FTX only when its receiver is the transmitting one.
    const bool on = !m_ananTestTone && m_fdvTxBandKey < 0 && (m_ftxDdc < 0 || m_ftxDdc != m_txDdc)
                    && !m_rttyTxIo.load(std::memory_order_relaxed);
    const double gain = m_codecProcOn ? kGainDb[std::clamp(m_codecProcLevel, 0, 2)] : 10.0;
    // ANAN fork build 1089 (a user: "every start the SSB power is gone until
    // COMP is pressed once"). The constructor's applyCodecProcessor(false, 0)
    // came here before m_txDsp existed: the cache below took "on, 10 dB" as
    // sent, nothing was sent, and every later push with the same values was
    // skipped -- TXA's compressor and leveler stayed off (some 10..20 dB less
    // speech level) until COMP changed the gain. Nothing to send to: the
    // cache is not touched; the constructor pushes once m_txDsp exists.
    if (!m_txDsp)
        return;
    if (on == m_txCompPushedOn && gain == m_txCompPushedGain)
        return;
    m_txCompPushedOn = on;
    m_txCompPushedGain = gain;
    if (m_txDsp) {
        QMetaObject::invokeMethod(m_txDsp, "setCompressor", Qt::QueuedConnection,
                                  Q_ARG(bool, on), Q_ARG(double, gain));
        QMetaObject::invokeMethod(m_txDsp, "setLeveler", Qt::QueuedConnection,
                                  Q_ARG(bool, on), Q_ARG(double, 10.0));
    }
}

void Hl2Backend::ananMonitorTx(const std::vector<float>& mono)
{
    // `mono` is the transmitted IQ demodulated (24 kHz, see the iqReady
    // connection). Only while keyed, and not when the receivers already play
    // (setTxAudioMonitor).
    if (!m_monEnabled || m_monLevel <= 0 || !m_keyed || m_txMonitor
        || mono.empty())
        return;
    // MON 1..100 -> -40..0 dB.
    const float g = std::pow(10.0f, (-40.0f + 0.4f * static_cast<float>(m_monLevel)) / 20.0f);
    const std::vector<float>& src = mono;
    m_monDiagN += mono.size();
    m_monScratch.resize(mono.size() * 2);
    for (std::size_t i = 0; i < mono.size(); ++i) {
        const float s = std::clamp(src[i] * g, -1.0f, 1.0f);
        m_monDiagPk = std::max(m_monDiagPk, std::abs(s));
        m_monScratch[2 * i] = s;
        m_monScratch[2 * i + 1] = s;
    }
    publishLegacyAudio(floatBytes(m_monScratch));
    // Build 373/374: the loudspeaker takes its frames from the audio thread's
    // stream (one producer per route in AudioEngine); MON reaches it straight
    // from the transmit thread (the onMonitor callback), not from here. The
    // call above feeds the other consumers (recorder, decoders' bus).
    // The codec gets MON from the transmit thread straight into the I/O
    // mixer's FIFO (ananMonToCodec); the direct path only when that mixer is
    // off (FDV).
    // Build 375: nor from here with the audio thread -- MON reaches the mixer
    // from the transmit thread, and the mixer's codec sink forwards it.
    if (m_codecIoMixActive || m_audioThreadActive)
        return;
    forwardSpeakerAudioToCodec(m_monScratch, true);
}

void Hl2Backend::ananUpdateMonWanted()
{
    const bool wanted = m_monEnabled && m_monLevel > 0 && !m_txMonitor;
    m_monIoWanted.store(wanted);
    // MON 1..100 -> -40..0 dB; the same level to the codec, whose volume law
    // (+10..+30 dB make-up) and soft knee apply on top (operator 29.10).
    m_monGainIo.store(wanted ? std::pow(10.0f, (-40.0f + 0.4f * static_cast<float>(m_monLevel)) / 20.0f) : 0.0f,
                      std::memory_order_relaxed);
    if (m_txEngine)
        m_txEngine->setMonitorWanted(wanted);
}

void Hl2Backend::ananMonToCodec(const std::vector<float>& mono)
{
    // Transmit thread. MON into the I/O-thread codec mixer's FIFO, both on
    // the radio's clock now (the modulator runs in step with the mic stream).
    const float g = m_monGainIo.load(std::memory_order_relaxed);
    if (g <= 0.0f || !m_keyedIo.load(std::memory_order_relaxed) || mono.empty())
        return;
    std::lock_guard<std::mutex> lock(m_codecMixMutex);
    if (!m_codecMixParams.active)
        return;
    for (float v : mono)
        m_monFifo.push_back(std::clamp(v * g, -1.0f, 1.0f));
    m_monCodecPushed += mono.size();   // build 971
    constexpr std::size_t kMonFifoMax = 4800;   // 200 ms at 24 kHz
    while (m_monFifo.size() > kMonFifoMax) {
        m_monFifo.pop_front();
        ++m_monCodecTrimmed;
    }
}

void Hl2Backend::setCodecMicContext(const TxCoordinator::Context& context)
{
    m_codecMicContext = context;
    if (m_txEngine)
        m_txEngine->setContext(context);
}

void Hl2Backend::ananWriteTxCapture(std::vector<float> raw, std::vector<float> mod, long long pttAt,
                                    long long keyAt)
{
    m_capRaw = std::move(raw);
    m_capMod = std::move(mod);
    m_capPttAt = pttAt;
    m_capKeyAt = keyAt;
    ananCaptureWrite();
}

void Hl2Backend::forwardSpeakerAudioToCodec(const std::vector<float>& mixed, bool fromMonitor)
{
    if (!fromMonitor && m_codecIoMixActive)
        return;   // the I/O-thread codec mixer sends the receive audio
    // THE ONE PLACE the speaker feed leaves for the radio's own codec, and it
    // is deliberately a tap on the EXISTING mix rather than a second mixer:
    // what the internal loudspeaker plays has to be what the host speaker
    // plays, including every fader, balance and mute the operator set. A
    // parallel path would drift the moment either side gained a control.
    if (!m_metis || !m_hw.hasLocalCodec() || mixed.empty())
        return;

    codecForward(mixed, codecSpeakerGain(), m_codecLastL, m_codecLastR, m_codecHavePrev);
}

float Hl2Backend::codecSpeakerGain() const
{
    // THE RADIO'S OWN LEVEL, which is not the application's. AudioEngine
    // applies the operator's volume as a device attenuation on the host's
    // QAudioSink, so it is not in these samples and no tap could find it —
    // see Hl2HardwareOptions::speakerLevelPercent for why that makes a
    // separate fader necessary rather than merely convenient.
    float speakerGain = m_hw.speakerGain();
    // ANAN-100D port: the receive mix runs ~-35 dBFS on band noise (measured
    // on the radio: peak 0.014), far too quiet for the codec, which wants line
    // level. The Codec volume is therefore a dB law with make-up gain:
    // 1..100 -> -10..+30 dB (50 = +10 dB), 0 = silent (operator, 29.10:
    // the former 80 = +30 dB is the new 100). A soft knee below
    // full scale keeps loud signals from clipping hard.
    if (m_hw.speakerLevelPercent > 0) {
        // Build 498: plus the operator's Codec Level Compensation.
        const float db = -10.0f + 0.4f * static_cast<float>(m_hw.speakerLevelPercent)
                         + static_cast<float>(m_codecCompDb);
        speakerGain = std::pow(10.0f, db / 20.0f);
    }
    return speakerGain;
}

// ANAN fork build 375: the same feed from the audio thread (Hl2AudioMixer's
// codec sink). It is the radio's own loudspeaker whenever the I/O-thread codec
// mixer is off -- in FreeDV, where the decoded speech exists only after the
// mixer thread's decoder -- and it went through the GUI thread until now
// (mixedBlockReady, ananMonitorTx). Reads atomics published by
// ananPushCodecMix(); has its own interpolator carry.
void Hl2Backend::codecForwardAudioThread(const std::vector<float>& mixed)
{
    if (!m_codecFwdActiveIo.load(std::memory_order_relaxed) || mixed.empty())
        return;
    const unsigned seq = m_codecFwdResetSeq.load(std::memory_order_relaxed);
    if (seq != m_codecAtResetSeen) {
        m_codecAtResetSeen = seq;
        m_codecAtHavePrev = false;
    }
    codecForward(mixed, m_codecFwdGainIo.load(std::memory_order_relaxed), m_codecAtLastL, m_codecAtLastR,
                 m_codecAtHavePrev);
}

void Hl2Backend::codecForward(const std::vector<float>& mixed, float speakerGain, float& lastL, float& lastR,
                              bool& havePrev)
{
    // 24 kHz -> 48 kHz: Hl2RxDsp outputs the engine's RX rate and EP2 runs at a
    // fixed 48 kHz, so this is an exact 2x linear interpolation (repetition
    // would mirror the baseband about 12 kHz). lastL / lastR carry the last
    // frame so the midpoint across a block boundary is correct.
    const std::size_t frames = mixed.size() / 2;
    if (frames == 0)
        return;
    std::vector<std::int16_t> out;
    out.reserve(frames * 4);              // 2 output frames x 2 channels

    if (speakerGain <= 0.0f) {
        // Silent, but the interpolator's carry still has to advance or the
        // first sample after the operator brings the level back up would be
        // interpolated out of a frame from before it went down — a click at
        // exactly the moment they are listening for one.
        lastL = mixed[2 * (frames - 1)];
        lastR = mixed[2 * (frames - 1) + 1];
        havePrev = true;
        return;
    }

    const auto toI16 = [speakerGain](float v) -> std::int16_t {
        v *= speakerGain;
        if (std::isfinite(v)) {
            constexpr float kKnee = 0.7f;
            const float a = std::abs(v);
            if (a > kKnee)
                v = std::copysign(kKnee + (1.0f - kKnee) * std::tanh((a - kKnee) / (1.0f - kKnee)), v);
        }
        // Non-finite first: a NaN fails both clamp comparisons and the cast
        // of it is undefined.
        if (!std::isfinite(v))
            return 0;
        // Symmetric clamp, 32767 not 32768: letting a full-scale sample wrap to
        // the negative rail is a click, and this is a speaker feed.
        v = std::clamp(v, -1.0f, 1.0f);
        return static_cast<std::int16_t>(v * 32767.0f);
    };

    float prevL = havePrev ? lastL : (mixed.size() > 0 ? mixed[0] : 0.0f);
    float prevR = havePrev ? lastR : (mixed.size() > 1 ? mixed[1] : 0.0f);
    for (std::size_t f = 0; f < frames; ++f) {
        const float l = mixed[2 * f];
        const float r = mixed[2 * f + 1];
        // Midpoint FIRST, then the sample itself: the interpolated frame sits
        // between the previous original and this one, so emitting it after
        // would put it half a sample into the future and delay the whole
        // stream by one output frame every block.
        out.push_back(toI16(0.5f * (prevL + l)));
        out.push_back(toI16(0.5f * (prevR + r)));
        out.push_back(toI16(l));
        out.push_back(toI16(r));
        prevL = l;
        prevR = r;
    }
    lastL = prevL;
    lastR = prevR;
    havePrev = true;

    QMetaObject::invokeMethod(
        m_metis, "submitSpeakerAudio", Qt::QueuedConnection,
        Q_ARG(QByteArray, QByteArray(reinterpret_cast<const char*>(out.data()),
                                     static_cast<qsizetype>(out.size()
                                         * sizeof(std::int16_t)))));
}

void Hl2Backend::applyAtuTuneRequest(bool tuning)
{
    if (!m_metis)
        return;
    // Gated on the operator's gateware-ATU declaration (an IO-board ATU over
    // I2C must never see this bit) and on m_txAllowed. exttuner.v leaves IDLE
    // on the bit alone (`if (enable) state_next = DELAY;`, enable =
    // cmd_data[20]), with no key or PTT; DELAY/TRY/HANG then assert txinhibit
    // (hermeslite_core.v: tx_en(tx_on & ~atu_txinhibit)) and TRY drives
    // `start` low to begin an external tune. Clearing is never gated: `tuning`
    // false always clears the bit.
    const bool request = tuning && m_hw.atuGateware && m_txAllowed;
    QMetaObject::invokeMethod(m_metis, "setAtuTuneRequest", Qt::QueuedConnection,
                              Q_ARG(bool, request));
}

void Hl2Backend::applyHardwareOptions(const Hl2HardwareOptions& next, bool persist)
{
    const Hl2HardwareOptions before = m_hw;
    m_hw = next;
    if (persist) {
        // Never write an empty radio_id row: RadioSettingsScope::isValid() only
        // requires a family, so an empty serial would write the family-wide
        // default and apply one radio's options (e.g. the dither bit) to every
        // HL2. Reachable before connect via invokeExtension; mirrors the guard
        // in applyFreqCalPpb().
        if (m_radioSerial.isEmpty()) {
            qCWarning(lcHl2) << "HL2: not persisting hardware options —"
                             << "no radio identity yet; applying for this session only";
        } else {
            Hl2HardwareOptions::save(
                RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial), m_hw);
        }
    }
    if (!m_metis)
        return;

    // EACH FIELD PUSHED ONLY IF IT MOVED, and through the setter that owns it
    // rather than by rebuilding the session. Every one of these is live-
    // changeable on a running stream: the config register rides every EP2
    // frame, the drive bank is a one-shot, the VersaClock sequence is a queue
    // of one-shots, and the codec gate is a flag the packet builder reads.
    // Reconnecting to apply them would drop the operator's audio to change a
    // checkbox.
    if (m_hw.ditherBitOnWire() != before.ditherBitOnWire()
        || m_hw.randomBit != before.randomBit) {
        QMetaObject::invokeMethod(m_metis, "setDitherRandomBits", Qt::QueuedConnection,
                                  Q_ARG(bool, m_hw.ditherBitOnWire()),
                                  Q_ARG(bool, m_hw.randomBit));
    }
    if (m_hw.hasLocalCodec() != before.hasLocalCodec()) {
        // The resampler's carry describes a stream that is about to stop or
        // start; either way the next block must not be interpolated out of it.
        m_codecHavePrev = false;
    m_codecFwdResetSeq.fetch_add(1, std::memory_order_relaxed);
        QMetaObject::invokeMethod(m_metis, "setLocalCodec", Qt::QueuedConnection,
                                  Q_ARG(bool, m_hw.hasLocalCodec()));
    }
    if (m_hw.hasLocalCodec() && m_hw.speakerLevelPercent == 0
        && before.speakerLevelPercent != 0) {
        // The fader stops new samples in forwardSpeakerAudioToCodec(), but
        // samples already queued would keep the speaker audible for up to 250 ms.
        QMetaObject::invokeMethod(m_metis, "clearSpeakerAudio", Qt::QueuedConnection);
    }
    if (m_hw.cl1RefClock != before.cl1RefClock) {
        // DSP setup is asynchronous; start() must consume the latest accepted
        // intent rather than overwrite the idle transport with its old snapshot.
        if (m_pendingConnect) {
            m_pendingConnect->mp.cl1RefClock = m_hw.cl1RefClock;
        }
        QMetaObject::invokeMethod(m_metis, "setCl1RefClock", Qt::QueuedConnection,
                                  Q_ARG(bool, m_hw.cl1RefClock));
        // AND ZERO THE MANUAL CORRECTION — through the one rule that owns it,
        // because the checkbox is not the only way the two documents can end up
        // disagreeing. See normalizeCl1Calibration().
        if (normalizeCl1Calibration("CL1 external reference engaged")) {
            if (m_pendingConnect) {
                m_pendingConnect->mp.rxFrequencyHz = ncoCommandHz(m_rx.front().ncoHz);
            }
            repushAllFrequencies();
        }
    }
    if (m_hw.atuGateware != before.atuGateware) {
        // Turning the option OFF mid-tune has to clear a request that is
        // already standing, which applyAtuTuneRequest() does because it
        // re-derives the bit from m_hw rather than from what was asked for.
        applyAtuTuneRequest(m_tuning);
    }
    if (m_hw.filterBoard != before.filterBoard || m_hw.n2adrHpf != before.n2adrHpf) {
        // Re-evaluated, not recomputed here: applyBandFilter() owns the
        // agree-or-bypass rule and the transmit override, and a second site
        // deciding the same byte is how the two drift apart.
        applyBandFilter("hardware options");
        publishWideState();
    }
}

std::optional<std::pair<bool, std::uint32_t>> Hl2Backend::pendingCl1ReferenceForTest() const
{
    if (!m_pendingConnect) {
        return std::nullopt;
    }
    return std::pair(m_pendingConnect->mp.cl1RefClock, m_pendingConnect->mp.rxFrequencyHz);
}

bool Hl2Backend::normalizeCl1Calibration(const char* why)
{
    // THE INVARIANT: an external 10 MHz reference at CL1 and a non-zero manual
    // correction cannot both stand. docs/architecture/hl2-frequency-calibration.md
    // §4: "When CL1 is locked, the manual ppb from this feature must be forced to
    // zero and the control disabled — otherwise we would correct an
    // already-correct clock."
    //
    // The two describe the same error in the same units and compose by
    // multiplication, so leaving a ppb standing under a disciplined reference
    // does not half-correct anything: it INTRODUCES exactly the error the
    // operator measured off the old crystal, permanently, against a clock that
    // no longer has it.
    //
    // ONE RULE, TWO CALLERS, and that is the point of the function. It ran only
    // inside applyHardwareOptions()' change-of-checkbox branch, which covers the
    // operator ticking the box and nothing else — not a connect that restores an
    // inconsistent pair, which is the case the review found.
    if (!m_hw.cl1RefClock || m_freqCalPpb == 0) {
        return false;
    }
    qCWarning(lcHl2) << "HL2:" << why << "— CL1 external reference is enabled with"
                     << "a manual frequency calibration of" << m_freqCalPpb
                     << "ppb standing; forcing it to 0"
                     << "(hl2-frequency-calibration.md §4)";
    m_freqCalPpb = 0;
    m_freqCalScale = Hl2FreqCal::scaleForPpb(0);
    // PERSISTED, not merely applied. The ppb lives in this radio's settings
    // document and a session-only zero would come back on the next connect,
    // which is the one place nobody would think to look for it. savePpb()
    // reports its own failure — it removes the row for a zero and warns if the
    // store refused — so a write that does not land is on the record rather than
    // silently repaired again next session.
    //
    // The empty-serial guard is applyFreqCalPpb()'s, restated because this does
    // not go through it: a row written with no identity becomes the family-wide
    // default that every HL2 without one of its own adopts (AGENTS.md).
    if (m_radioSerial.isEmpty()) {
        qCWarning(lcHl2) << "HL2: not persisting the forced zero —"
                         << "no radio identity yet; applying for this session only";
    } else {
        Hl2FreqCal::savePpb(RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial), 0);
    }
    return true;
}

void Hl2Backend::applyFreqCalPpb(int ppb, bool persist)
{
    const int clamped = Hl2FreqCal::clampPpb(ppb);
    if (persist) {
        // Never write an empty radio_id row (AGENTS.md): RadioSettingsScope
        // falls back exact-radio → family-wide on read, so a row written with no
        // identity is silently adopted by every HL2 that has none of its own —
        // exactly the contamination the per-MAC key exists to prevent.
        // m_radioSerial is only assigned in connectRadio(), so this is reachable
        // before the first connect and from a hand-built connect request.
        if (m_radioSerial.isEmpty()) {
            qCWarning(lcHl2) << "HL2: not persisting frequency calibration —"
                             << "no radio identity yet; applying for this session only";
        } else {
            Hl2FreqCal::savePpb(RadioSettingsScope(QStringLiteral("hl2"), m_radioSerial),
                                clamped);
        }
    }
    if (clamped == m_freqCalPpb)
        return;                       // no-op: do not churn every NCO for nothing
    m_freqCalPpb = clamped;
    m_freqCalScale = Hl2FreqCal::scaleForPpb(clamped);
    qCInfo(lcHl2) << "HL2: frequency calibration" << clamped << "ppb"
                  << "— effective clock"
                  << Hl2FreqCal::effectiveClockHz(clamped, Hl2FreqCal::kAnanClockHz) << "Hz";
    repushAllFrequencies();
}

// ── Build 633: automatic frequency calibration ──────────────────────────────

namespace {
// ~1.4 s of IQ at 48..192 kHz (bin 0.73 Hz at 192 kHz), capped at 2^20 samples.
std::size_t freqCalSamples(double rateHz)
{
    std::size_t n = 65536;
    while (n < (1u << 20) && static_cast<double>(n) < rateHz * 1.3)
        n <<= 1;
    return n;
}
// The carrier is searched within +-1 kHz of where the current correction puts
// it, wider on the high bands so the whole range of the correction is covered
// (build 635: +-200 ppm, Hl2FreqCal::kMaxPpb).
double freqCalWindowHz(double refHz)
{
    return std::max(1000.0, refHz * (Hl2FreqCal::kMaxPpb + 5'000) * 1e-9);
}
} // namespace

void Hl2Backend::freqCalStart(quint64 requestId, double refHz)
{
    auto refuse = [this, requestId](const QString& why) {
        qCInfo(lcHl2).noquote() << "ANAN: frequency calibration refused --" << why;
        if (requestId != 0)
            emit extensionError(requestId, why);
    };
    if (m_fcalBusy)
        return refuse(QStringLiteral("A calibration is already running."));
    if (!m_connected || !m_metis)
        return refuse(QStringLiteral("The radio is not connected."));
    if (m_keyed || m_radioPtt)
        return refuse(QStringLiteral("Not possible while transmitting."));
    if (!(refHz >= 100'000.0 && refHz <= 60'000'000.0))
        return refuse(QStringLiteral("No reference frequency."));
    if (xvtrOffsetHz(refHz) != 0.0)
        return refuse(QStringLiteral("The reference is on a transverter band."));
    const double rate = static_cast<double>(m_sampleRateHz);
    const double win = freqCalWindowHz(refHz);
    int rx = -1;
    double best = 0.0;
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        const double d = std::abs(refHz - m_rx[i].ncoHz);
        if (d + win < 0.45 * rate && (rx < 0 || d < best)) {
            rx = static_cast<int>(i);
            best = d;
        }
    }
    if (rx < 0)
        return refuse(QStringLiteral("%1 MHz is outside the receivers' band.").arg(refHz / 1e6, 0, 'f', 6));
    m_fcalBusy = true;
    m_fcal = FreqCalRun{};
    m_fcal.requestId = requestId;
    m_fcal.refHz = refHz;
    m_fcal.rx = rx;
    m_fcal.rateHz = rate;
    m_fcal.oldPpb = m_freqCalPpb;
    m_fcal.pass = 1;
    qCInfo(lcHl2).nospace().noquote() << "ANAN: frequency calibration on " << QString::number(refHz, 'f', 0)
                            << " Hz, receiver " << rx + 1 << " (NCO "
                            << QString::number(m_rx[static_cast<std::size_t>(rx)].ncoHz, 'f', 0) << " Hz, "
                            << rate << " Hz), correction now " << m_freqCalPpb << " ppb";
    freqCalArm();
}

void Hl2Backend::freqCalArm()
{
    if (m_fcal.rx < 0 || static_cast<std::size_t>(m_fcal.rx) >= m_rx.size())
        return freqCalFinish(false, QStringLiteral("The receiver went away."));
    const Receiver& r = m_rx[static_cast<std::size_t>(m_fcal.rx)];
    m_fcal.ncoHz = r.ncoHz;
    m_fcal.regHz = static_cast<double>(ncoCommandHz(r.ncoHz));
    m_fcalBuf.assign(freqCalSamples(m_fcal.rateHz), {});
    m_fcalFill.store(0, std::memory_order_relaxed);
    m_fcalRxIo.store(m_fcal.rx, std::memory_order_relaxed);
    m_fcal.clock.start();
    m_fcalArmed.store(true, std::memory_order_release);
    if (!m_fcalPoll) {
        m_fcalPoll = new QTimer(this);
        m_fcalPoll->setInterval(50);
        connect(m_fcalPoll, &QTimer::timeout, this, [this] {
            if (!m_fcalBusy) {
                m_fcalPoll->stop();
                return;
            }
            if (!m_fcalArmed.load(std::memory_order_acquire)
                && m_fcalFill.load(std::memory_order_relaxed) >= m_fcalBuf.size()) {
                m_fcalPoll->stop();
                freqCalCaptured();
            } else if (m_fcal.clock.elapsed() > 5000 || !m_connected) {
                m_fcalArmed.store(false, std::memory_order_release);
                m_fcalPoll->stop();
                freqCalFinish(false, QStringLiteral("No samples from the receiver."));
            }
        });
    }
    m_fcalPoll->start();
}

void Hl2Backend::freqCalCaptured()
{
    // The I/O thread is done with the buffer (m_fcalArmed is false). A move of
    // the NCO or a key meanwhile voids the capture.
    if (m_keyed || m_radioPtt)
        return freqCalFinish(false, QStringLiteral("Transmitting during the measurement."));
    if (static_cast<std::size_t>(m_fcal.rx) >= m_rx.size()
        || m_rx[static_cast<std::size_t>(m_fcal.rx)].ncoHz != m_fcal.ncoHz
        || static_cast<double>(m_sampleRateHz) != m_fcal.rateHz)
        return freqCalFinish(false, QStringLiteral("The receiver was retuned during the measurement."));
    auto samples = std::make_shared<std::vector<std::complex<float>>>(std::move(m_fcalBuf));
    m_fcalBuf.clear();
    const double fs = m_fcal.rateHz;
    const double expect = m_fcal.refHz - m_fcal.regHz;
    const double win = freqCalWindowHz(m_fcal.refHz);
    auto* watcher = new QFutureWatcher<anan::FreqCalPeak>(this);
    connect(watcher, &QFutureWatcher<anan::FreqCalPeak>::finished, this, [this, watcher] {
        const anan::FreqCalPeak pk = watcher->result();
        watcher->deleteLater();
        if (!m_fcalBusy)
            return;
        const QString where = QStringLiteral("%1 MHz").arg(m_fcal.refHz / 1e6, 0, 'f', 6);
        if (!pk.found || pk.snrDb < 20.0) {
            return freqCalFinish(false,
                QStringLiteral("No carrier strong enough within ±%1 Hz of %2: the peak is %3 dBFS, "
                               "%4 dB above the noise (20 dB needed).")
                    .arg(qRound(freqCalWindowHz(m_fcal.refHz)))
                    .arg(where)
                    .arg(pk.levelDb, 0, 'f', 1)
                    .arg(pk.snrDb, 0, 'f', 1));
        }
        const double ppb = anan::freqCalPpbFrom(m_fcal.refHz, pk.offsetHz, m_fcal.regHz);
        qCInfo(lcHl2).nospace().noquote() << "ANAN: frequency calibration pass " << m_fcal.pass << ": carrier "
                                << QString::number(pk.offsetHz, 'f', 3) << " Hz from the NCO (register "
                                << QString::number(m_fcal.regHz, 'f', 0) << " Hz), "
                                << QString::number(pk.levelDb, 'f', 1) << " dBFS, SNR "
                                << QString::number(pk.snrDb, 'f', 1) << " dB -> "
                                << QString::number(ppb, 'f', 1) << " ppb";
        if (m_fcal.pass == 1) {
            if (std::abs(ppb) > Hl2FreqCal::kMaxPpb) {
                return freqCalFinish(false,
                    QStringLiteral("The carrier near %1 is %2 ppm off — more than %3 ppm: "
                                   "probably not the reference signal.")
                        .arg(where)
                        .arg(ppb / 1000.0, 0, 'f', 2)
                        .arg(Hl2FreqCal::kMaxPpb / 1000));
            }
            m_fcal.ppb1 = ppb;
            m_fcal.offset1 = pk.offsetHz;
            m_fcal.level1 = pk.levelDb;
            m_fcal.snr1 = pk.snrDb;
            // Pass 2: the new correction applied (live), the same signal again.
            m_fcal.pass = 2;
            applyFreqCalPpb(static_cast<int>(std::lround(ppb)), /*persist=*/false);
            QTimer::singleShot(600, this, [this] {
                if (m_fcalBusy)
                    freqCalArm();
            });
            return;
        }
        // Pass 2: both passes measure the same clock; they must agree.
        const double diffHz = (ppb - m_fcal.ppb1) * 1e-9 * m_fcal.refHz;
        const double moveHz = (m_fcal.ppb1 - m_fcal.oldPpb) * 1e-9 * m_fcal.refHz;
        const double tolHz = std::max(0.5, 0.2 * std::abs(moveHz));
        const int finalPpb = static_cast<int>(std::lround(0.5 * (ppb + m_fcal.ppb1)));
        const double residualHz = pk.offsetHz - (m_fcal.refHz - m_fcal.regHz);
        QVariantMap res{
            {QStringLiteral("ppb"), finalPpb},
            {QStringLiteral("oldPpb"), m_fcal.oldPpb},
            {QStringLiteral("refHz"), m_fcal.refHz},
            {QStringLiteral("errorHz"), (m_fcal.ppb1 - m_fcal.oldPpb) * 1e-9 * m_fcal.refHz},
            {QStringLiteral("residualHz"), residualHz},
            {QStringLiteral("levelDb"), m_fcal.level1},
            {QStringLiteral("snrDb"), m_fcal.snr1},
        };
        if (std::abs(diffHz) > tolHz) {
            return freqCalFinish(false,
                QStringLiteral("The check did not agree (%1 Hz apart at %2) — the signal is not "
                               "steady enough. The old correction is kept.")
                    .arg(diffHz, 0, 'f', 2)
                    .arg(where));
        }
        applyFreqCalPpb(finalPpb, /*persist=*/true);
        freqCalFinish(true, QString(), res);
    });
    watcher->setFuture(QtConcurrent::run([samples, fs, expect, win] {
        return anan::freqCalFindCarrier(*samples, fs, expect, win);
    }));
}

void Hl2Backend::freqCalFinish(bool ok, const QString& text, const QVariantMap& result)
{
    m_fcalArmed.store(false, std::memory_order_release);
    if (m_fcalPoll)
        m_fcalPoll->stop();
    if (!ok && m_freqCalPpb != m_fcal.oldPpb)
        applyFreqCalPpb(m_fcal.oldPpb, /*persist=*/false);   // the stored value is still the old one
    m_fcalBusy = false;
    const quint64 id = m_fcal.requestId;
    m_fcal.requestId = 0;
    if (ok) {
        qCInfo(lcHl2).nospace() << "ANAN: frequency calibration done: " << result.value(QStringLiteral("ppb")).toInt()
                                << " ppb (was " << result.value(QStringLiteral("oldPpb")).toInt() << ")";
        if (id != 0)
            emit extensionResult(id, result);
    } else {
        qCInfo(lcHl2).noquote() << "ANAN: frequency calibration failed --" << text;
        if (id != 0)
            emit extensionError(id, text);
    }
}

void Hl2Backend::submitTxAudio(const QByteArray& int16Stereo, int sampleRateHz,
                               TxAudioSource source,
                               const TxCoordinator::Context& context)
{
    if (!context.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    // Only modulate while actually keyed. Feeding the modulator unkeyed would
    // fill the transmit queue with audio that goes out the instant MOX asserts —
    // the operator would hear the last second of the shack on their first
    // syllable.
    // Build 374: this function reads atomics only -- it runs on the audio
    // thread (submitTxAudioDirect) as well as on the backend's.
    if (!m_txDsp || !m_keyedIo.load(std::memory_order_relaxed) || int16Stereo.isEmpty())
        return;
    // ANAN-100D port: with the radio's microphone selected the computer's is
    // not used (the codec path feeds the modulator itself). Other sources --
    // DAX / TCI clients, generated audio -- still come through here.
    if (m_micFromRadioIo.load(std::memory_order_relaxed) && source == TxAudioSource::Microphone)
        return;
    // Build 380: in the FTX mode the microphone does not reach the transmitter
    // (either microphone: both arrive here tagged Microphone).
    // Build 391: nor anything else that comes this way (TCI / DAX clients,
    // generated audio): the mode's waveform goes to the modulator on the
    // transmit thread (AnanTxEngine), and nothing may be mixed into it.
    if (m_ftxMicHoldIo.load(std::memory_order_relaxed))
        return;
    // Build 1109: nor in RTTY (the RTTY keyer's waveform, AnanTxEngine).
    if (m_rttyTxIo.load(std::memory_order_relaxed))
        return;
    // Build 1096: a two-tone TUNE -- AnanTxEngine feeds the modulator silence
    // for the generator; no computer microphone or client audio beside it.
    if (m_tuneTwoToneIo.load(std::memory_order_relaxed))
        return;
    // Sticky per transmission until #5647 gives it a job in TxAudioSource
    // (see Hl2Backend.h). Assumes sources never interleave within one
    // transmission. EngineGenerated's only producer, startWsprPump(), is
    // fenced from the mic path (setDaxTxMode(true); onTxAudioReady() returns on
    // m_daxTxMode) and from TCI/DAX (feedDaxTxAudio() returns while the beacon
    // is active). Hl2TxDsp::processAudioBlock also drops m_inBuffer residue on
    // a mid-transmission source change, with a warning. Anyone changing the
    // mic-capture gate or adding an engine feed must re-check these fences.
    if (source == TxAudioSource::ClientLeveled)
        m_txAudioClientLeveled.store(true, std::memory_order_relaxed);
    // The unkey diagnostic must not tell a WSPR beacon to raise its mic gain.
    // Engine-generated audio has no mic slider in its path at all now, so
    // "raise mic gain" would point at a control that cannot move it.
    if (source == TxAudioSource::EngineGenerated)
        m_txAudioEngineGenerated.store(true, std::memory_order_relaxed);
    if (sampleRateHz != 24000) {
        // Stated rather than silently resampled: the modulator's upsampler
        // assumes this rate, and a mismatch transmits at the wrong pitch.
        static bool warned = false;
        if (!warned) {
            warned = true;
            qWarning() << "Hl2Backend: TX audio arrived at" << sampleRateHz
                       << "Hz, expected 24000 — not transmitting";
        }
        return;
    }

    // Interleaved stereo to mono. AudioEngine duplicates the mic across both
    // channels, so averaging is right for that and still sane if they differ.
    const auto* pcm = reinterpret_cast<const qint16*>(int16Stereo.constData());
    const int frames = static_cast<int>(int16Stereo.size() / sizeof(qint16)) / 2;
    std::vector<float> mono(static_cast<std::size_t>(frames));
    for (int n = 0; n < frames; ++n) {
        const float l = static_cast<float>(pcm[2 * n]) / 32768.0f;
        const float r = static_cast<float>(pcm[2 * n + 1]) / 32768.0f;
        mono[static_cast<std::size_t>(n)] = 0.5f * (l + r);
    }
    // ANAN-100D port: FDV -- the microphone becomes libfdv's modem audio.
    // ANAN fork build 343 (operator, 13.11: "the encoder's output goes to the
    // modulator through the microphone path, that is silly: the microphone
    // through the microphone processing, the encoder's output straight to the
    // modulator"). It was: microphone -> encoder -> MIC gain -> TXA compressor
    // (10..20 dB) + leveler -> modulator, i.e. the speech controls worked on
    // the modem signal and the encoder got the microphone unprocessed. Now:
    // microphone -> MIC gain -> speech compressor -> encoder -> modulator
    // (tagged EngineGenerated: no MIC gain; the TXA compressor and leveler
    // are off while FreeDV owns the transmitter, pushTxCompressor). The TXA
    // ALC stays, as in MicronSDR (DspUnit::SetMode: "without the speech
    // processing -- the ALC stays"); libfdv's output peaks near full scale
    // for it (fdv_engine.cpp RADE_TX_GAIN / C2_TX_GAIN), so no gain is added.
    if (!(m_fdv && m_fdv->txRunning()) && source == TxAudioSource::Microphone)
        procCompProcess(mono);   // build 719; FreeDV has its own (fdvSpeechProcess)
    if (m_fdv && m_fdv->txRunning()) {
        if (source != TxAudioSource::EngineGenerated) {
            const float g = m_micGainIo.load(std::memory_order_relaxed);
            for (float& v : mono)
                v *= g;
        }
        {
            std::lock_guard<std::mutex> lock(m_fdvTxMutex);
            if (source == TxAudioSource::Microphone)
                fdvSpeechProcess(mono);
            fdvPublishMod(mono);   // build 350
        }
        m_fdv->processTx(mono);
        source = TxAudioSource::EngineGenerated;
    }
    // PC-clocked audio feeds the modulator: the DUC queue needs the larger
    // prime (the radio's clock still paces the DUC).
    if (m_metis)
        static_cast<anan::P2Transport*>(m_metis)->setTxPrimeSamples(kTxPrimeComputer, true);
    QMetaObject::invokeMethod(m_txDsp,
                              [dsp = m_txDsp, mono = std::move(mono), source, context] {
        dsp->processAudioBlock(mono, source, context);
    }, Qt::QueuedConnection);
}

void Hl2Backend::submitTxAudioDirect(const QByteArray& int16Stereo, int sampleRateHz, TxAudioSource source,
                                     const TxCoordinator::Context& context)
{
    // The fence RadioModel::submitTxAudio() puts around the backend call: the
    // dispatch stays counted until this returns, so a cancellation either
    // wins the check or waits for the block to be handed on.
    const TxCoordinator::Dispatch dispatch = context.beginDispatch(TxCoordinator::monotonicMs());
    if (!dispatch)
        return;
    if (m_keyedIo.load(std::memory_order_relaxed)) {
        if (m_txInGapClock.isValid())
            m_txInMaxGapMs = std::max(m_txInMaxGapMs, m_txInGapClock.restart());
        else
            m_txInGapClock.start();
        ++m_txInBlocks;
        if (!m_txInDiagClock.isValid()) {
            m_txInDiagClock.start();
        } else if (m_txInDiagClock.elapsed() >= 5000) {
            qCInfo(lcHl2).nospace() << "TX audio diag (audio thread): " << m_txInBlocks
                                    << " blocks from the computer, longest gap " << m_txInMaxGapMs << " ms";
            m_txInDiagClock.restart();
            m_txInBlocks = 0;
            m_txInMaxGapMs = 0;
        }
    } else {
        // Between overs: the pause is not a gap.
        m_txInGapClock.invalidate();
        m_txInDiagClock.invalidate();
        m_txInBlocks = 0;
        m_txInMaxGapMs = 0;
    }
    submitTxAudio(int16Stereo, sampleRateHz, source, context);
}

void Hl2Backend::fdvTxFromRadioMic(std::vector<float> mono, const TxCoordinator::Context& ctx)
{
    // Transmit thread (AnanTxEngine's callback). `mono` is the radio
    // microphone after MIC gain; its speech processing, then the encoder.
    // What comes out is the modem signal: engine-generated, no microphone
    // control acts on it. m_txDsp lives on this thread: a direct call.
    if (!m_fdv || !m_fdv->txRunning() || !m_txDsp)
        return;
    {
        std::lock_guard<std::mutex> lock(m_fdvTxMutex);
        fdvSpeechProcess(mono);
        fdvPublishMod(mono);
    }
    m_fdv->processTx(mono);
    m_txDsp->processAudioBlock(mono, TxAudioSource::EngineGenerated, ctx);
}

void Hl2Backend::setTxTestTone(double offsetHz, double amplitude, const TxCoordinator::Operation& operation)
{
    if (!TxCoordinator::Command{operation, amplitude > 0.0}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (!m_metis)
        return;
    // Whoever calls this owns the tone. setTune() re-asserts ownership straight
    // after, which is what lets keying distinguish "a carrier TUNE left behind"
    // from "a tone the operator asked for".
    m_toneFromTune = false;
    if (amplitude > 0.0 && !m_txAllowed) {
        qWarning() << "Hl2Backend: test tone refused — transmit not available";
        return;
    }
    QMetaObject::invokeMethod(m_metis, [metis = m_metis, offsetHz, amplitude, operation] {
        metis->setTxTestTone(offsetHz, amplitude, operation);
    }, Qt::QueuedConnection);
}

void Hl2Backend::setTxAudioMonitor(bool on)
{
    m_txMonitor = on;
    ananUpdateMonWanted();
    // Applies immediately while keyed. Every receiver, matching setKeying();
    // mixReceiverAudio() also honours m_txMonitor. applyRxAudioMute() stamps
    // SliceSamplingGate on resume. No #5497 hold here: that covers the PA's
    // T/R turnaround, and a monitor change while keyed must take effect now.
    const bool keyed = m_keyed || m_radioPtt;
    if (keyed && !on) {
        if (m_unkeyUnmuteTimer) {
            m_unkeyUnmuteTimer->stop();
        }
        applyRxAudioMute(true);
    } else if (!on && !keyed && m_unkeyUnmuteTimer && m_unkeyUnmuteTimer->isActive()) {
        // Unkeyed with the post-unkey hold armed: monitor OFF leaves the
        // timer running and the receiver muted until it expires, so it cannot
        // unmute inside the T/R turnaround. Monitor ON takes the immediate
        // path below.
    } else {
        applyRxAudioMute(false);
        if (m_unkeyUnmuteTimer) {
            m_unkeyUnmuteTimer->stop();   // overtaken, or answered on purpose
        }
    }
}

// ANAN fork build 975: the TUNE's two-tone -- the TXA's generator after the
// ALC (Hl2TxDsp::setTwoTone, the tones on the transmit sideband), with the
// PureSignal panel's frequencies and level, as its own 2 Tone button.
void Hl2Backend::ananTuneTwoTone(bool on)
{
    if (on == m_tuneTwoToneActive)
        return;
    m_tuneTwoToneActive = on;
    // Build 1096: the modulator runs on silence for the generator (AnanTxEngine),
    // and nothing else is mixed into it (submitTxAudio).
    m_tuneTwoToneIo.store(on, std::memory_order_relaxed);
    if (m_txEngine)
        m_txEngine->setTwoToneFeed(on);
    if (m_ps) {
        m_ps->setTwoTone(on);
    } else if (m_txDsp) {
        QMetaObject::invokeMethod(m_txDsp, "setTwoTone", Qt::QueuedConnection,
                                  Q_ARG(bool, on), Q_ARG(double, 700.0),
                                  Q_ARG(double, 1900.0), Q_ARG(double, 0.49));
    }
}

void Hl2Backend::setTune(bool on, int tunePowerPercent, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    if (!TxCoordinator::Command{operation, on}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    // Tune is the test tone at zero offset (a carrier on the TX NCO) with
    // keying held. Carrier up before keying; key down before the carrier on
    // release. Drive comes from TUNE power, since the carrier is full-scale.
    // The RF power restore lives in setKeying(false), where all unkey paths
    // converge, so m_tuning is set here only on the way up and setKeying()
    // clears it.
    if (on) {
        m_tuning = true;
        RttyTx::instance().setTuneHold(true);   // build 1109: TUNE sends no RTTY text
        m_tuneOperation = operation;
        ananPushCwKeyer();   // build 668: no FPGA keyer under the TUNE carrier (CW)
        // BEFORE the carrier, not after. The HL2's AH-4 handler samples the
        // request alongside the key, and raising it after the tone is already
        // radiating leaves the first moments of the tune un-requested — which
        // on some ATUs is long enough to be a transmission the tuner ignores.
        // No-op unless the operator declared the gateware owns the tuner.
        applyAtuTuneRequest(true);
        // Straight to the drive register rather than through setTxPower(), which
        // would overwrite the saved RF power we have to restore on release.
        if (tunePowerPercent >= 0) {
            if (recordTunePower(tunePowerPercent)) {
                notifyOperatingStateChanged();
            }
            applyDrive(tunePowerPercent);
            m_rfDriveOwed = true;
        }
        // ANAN fork build 975 (operator, 04.12: "TUNE sends its tone on the
        // centre frequency -- in SSB that gives no audible tone; offset it by
        // 700 Hz so the carrier is seen and heard; and make the right-click
        // two-tone work"). USB / LSB: the carrier 700 Hz inside the passband
        // (+700 USB, -700 LSB in the TXA's convention -- build 986: the
        // transport's tone now made as WDSP's, Q = -sin), or, with Two Tone
        // chosen, the TXA two-tone instead of the carrier. Other modes keep
        // the carrier on the frequency.
        // Build 1024 (operator, 09.12: "put the TUNE signal back on the
        // filter's zero frequency"): the single carrier is on the tuned
        // frequency again in every mode (offset 0); the two-tone stays.
        {
            const Receiver* txr = rx(m_txDdc);
            const QString mode = txr ? txr->mode.toUpper() : QString();
            const bool usb = mode == QLatin1String("USB");
            const bool lsb = mode == QLatin1String("LSB");
            if (m_tuneTwoTone && (usb || lsb)) {
                setTxTestTone(0.0, 0.0, operation);   // the transport's carrier stays off
                ananTuneTwoTone(true);
            } else {
                setTxTestTone(0.0, kHl2CarrierAmplitude, operation);   // build 1024: on the frequency
            }
            qInfo() << "Hl2Backend: ANAN TUNE in" << mode << "->"
                    << (m_tuneTwoToneActive ? "two-tone" : "carrier on the frequency");
        }
        m_toneFromTune = true;   // set AFTER: setTxTestTone clears the flag
        // ANAN-100D port: the protocol's tuner start bit, held for the TUNE.
        if (m_metis)
            QMetaObject::invokeMethod(m_metis, "setTunerStart", Qt::QueuedConnection,
                                      Q_ARG(bool, true));
        applyKeying(true, operation, completion, false);   // build 1049: not a MOX hold
    } else if (m_moxKeyHeld && m_keyed) {
        // Build 1049 (operator, 12.12: "if MOX is on, the transmission must
        // stay until MOX is released, even if TUNE was pressed and released
        // meanwhile"). MOX still holds the key: the TUNE carrier ends, the
        // transmission goes on as the MOX over (mic audio) -- no unkey. The
        // tune state the unkey would clear is cleared here, and the
        // operator's RF drive comes back at once (still keyed: no RF tail).
        m_tuning = false;
        RttyTx::instance().setTuneHold(false);   // build 1109
        m_tuneOperation = {};
        applyAtuTuneRequest(false);
        setTxTestTone(0.0, 0.0, operation);
        if (m_tuneTwoToneActive)
            ananTuneTwoTone(false);   // build 975
        ananPushCwKeyer();   // build 668: the FPGA keyer back (CW) after the carrier
        if (m_metis)
            QMetaObject::invokeMethod(m_metis, "setTunerStart", Qt::QueuedConnection,
                                      Q_ARG(bool, false));
        if (m_rfDriveOwed) {
            m_rfDriveOwed = false;
            applyDrive(m_rfPowerPercent);
        }
        applyTuneMemoryFor(m_currentPowerKey);
        qInfo() << "Hl2Backend: TUNE released under MOX -- the carrier ends, the MOX transmission stays";
        if (m_metis)
            QMetaObject::invokeMethod(m_metis, [completion] { completion.finish(); }, Qt::QueuedConnection);
    } else {
        applyKeying(false, operation, completion, false);   // clears m_tuning and restores the operator's RF power
        setTxTestTone(0.0, 0.0, operation);
        if (m_tuneTwoToneActive)
            ananTuneTwoTone(false);   // build 975
        ananPushCwKeyer();   // build 668: the FPGA keyer back (CW) after the carrier
        if (m_metis)
            QMetaObject::invokeMethod(m_metis, "setTunerStart", Qt::QueuedConnection,
                                      Q_ARG(bool, false));
        // A mode group changed under the carrier held its TUNE power back
        // (applyTuneMemoryFor); with the carrier down it applies now.
        applyTuneMemoryFor(m_currentPowerKey);
    }
}

// Recorded for the band whether or not a carrier is up. Drive only, straight
// to the register: m_rfPowerPercent stays the value the unkey restores. A
// carrier whose admission has lapsed takes no drive change.
void Hl2Backend::setTunePower(int percent)
{
    if (recordTunePower(percent)) {
        notifyOperatingStateChanged();
    }
    if (!m_tuning
        || !TxCoordinator::Command{m_tuneOperation, true}.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    applyDrive(percent);
    m_rfDriveOwed = true;
}

bool Hl2Backend::recordTunePower(int percent)
{
    const int clamped = std::clamp(percent, 0, 100);
    if (clamped == m_tunePowerPercent) {
        return false;
    }
    m_tunePowerPercent = clamped;
    if (!m_currentPowerKey.isEmpty()) {
        m_tuneByBand.insert(m_currentPowerKey, clamped);
    }
    // First-set-wins baseline for bands never tuned, as for drive.
    if (m_tuneDefaultPercent < 0) {
        m_tuneDefaultPercent = clamped;
    }
    return true;
}

void Hl2Backend::applyTuneMemoryFor(const QString& bandKey)
{
    // Unlike drive there is no safe floor to invent: with nothing remembered
    // TransmitModel's TUNE power stands, and the next operator change records it.
    // Not under a carrier: the drive it runs at is the one the slider shows.
    const int tune = m_tuneByBand.value(bandKey, m_tuneDefaultPercent);
    if (m_tuning || tune < 0 || tune == m_tunePowerPercent) {
        return;
    }
    m_tunePowerPercent = tune;
    TransmitDelta delta;
    delta.tunePower = tune;
    emit transmitChanged(delta);
}

// The radio keeps radiating after the MOX-off frame: keyed IQ already in its TX
// FIFO drains (tx_buffer_latency, radio.v:934) and the last sample is held for
// ptt_hang_time (radio.v:935, 1036-1047), while drive applies at once
// (ad9866ctrl.v:134-140). So the band filter and an owed RF drive wait.
void Hl2Backend::beginTxTail()
{
    m_txTailPending = true;
    if (m_txTailHoldMs <= 0) {
        finishTxTail();
        return;
    }
    if (!m_txTailTimer->isActive()) {
        m_txTailTimer->start(m_txTailHoldMs + m_unkeyRfTailMs);   // build 632: MOX drops after the RF tail
    }
}

void Hl2Backend::cancelTxTail()
{
    if (m_txTailTimer) {
        m_txTailTimer->stop();
    }
    m_txTailPending = false;
}

void Hl2Backend::finishTxTail()
{
    if (!m_txTailPending || m_keyed) {
        return;
    }
    m_txTailPending = false;
    applyBandFilter("unkey");
    if (m_rfDriveOwed && !m_tuning) {
        m_rfDriveOwed = false;
        applyDrive(m_rfPowerPercent);
    }
}

// Clamp, map to the drive register, and honour the transmit gate. Shared by
// setTxPower(), setTune() and setTunePower() so the mapping — whose coarseness
// is documented in setTxPower() — exists once and cannot drift between them.
void Hl2Backend::applyDrive(int percent)
{
    // Drive is gated exactly like keying. setTxDriveLevel writes the PA-enable
    // bit (0x09[19]) every frame, so an ungated call — e.g. the push-current-
    // power-on-connect path with a default rfPower of 100 — would bias the PA on
    // uncommanded in a transmit-BLOCKED session, defeating connectRadio()'s
    // deliberate drive=0 safety seed. Assert drive off instead. (#4449 review)
    if (!m_txAllowed) {
        setTxDriveLevel(0);
        return;
    }
    int clamped = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
    // ANAN fork build 1072: PA protection holds the drive down (not TUNE's).
    if (m_paProtActive && !m_tuning)
        clamped = std::min(clamped, m_paProtPercent);
    // ANAN-100D port (operator, 29.10: "no power in SSB" -- 40 m at 11 %
    // wrote drive 28/255, about 1 W). The drive byte is an amplitude, so
    // output power goes with its square; a linear percent made the slider
    // useless below ~50 %. Like Thetis, the slider is in POWER: drive =
    // full * sqrt(percent / 100). "full" is the drive for 100 W, measured
    // 29.10: drive 112 gave 48 W (wattmeter) -> 112 * sqrt(100/48) = 162.
    // "AnanDriveFor100W" trims it without a rebuild (read once).
    static const int kFull = [] {
        const int v = AppSettings::instance()
                          .value(QStringLiteral("AnanDriveFor100W"), 162).toInt();
        return std::clamp(v, 40, 255);
    }();
    (void)kFull;   // superseded by the per-band PA Level Calibration below
    // ANAN-100D port (operator, 31.10): PA Level Calibration (ANAN Hardware
    // page) -- per band the drive, in % of the full byte, that 100 % on the
    // power sliders means. Default 64 % = 162/255, the old 100 W figure.
    m_ananLastDrivePercent = clamped;
    const int cal = ananPaCalPercent();
    // ANAN-100D port (operator, 06.11: "half the slider is much more than
    // half the power", worst on TUNE, whose carrier is full scale): the
    // sqrt law above holds for a PA whose output goes with drive^2; one in
    // compression at the 100 % point gives more than half at 50 %. The PA's
    // real law is output ~ drive^gamma, and the slider takes
    // drive = full * (percent / 100)^(1 / gamma): watts proportional to the
    // slider. gamma = 2 would be the ideal PA (the old law); the operator
    // measured 0.91 with a wattmeter (06.11, build 174's two-point method),
    // and that was a constant (build 179).
    // Operator, 07.11 (build 193): another radio has a quite different PA, so
    // it is a setting again, given as the MID-SCALE point: the drive, in % of
    // the calibrated full drive, that the sliders give at 50 % (Setup > Radio >
    // PA Power Law, key AnanPaMidDrivePct, the same for RF Power and Tune).
    // drive(p) = full * (p/100)^e with 0.5^e = mid/100, so e = -log2(mid/100);
    // mid 46.7 % is the operator's measured gamma 0.91 (0.5^(1/0.91)), 70.7 %
    // the ideal square-law PA.
    const double mid = ananPaMidDrivePercent();
    const double e = -std::log2(mid / 100.0);
    m_ananPaCalApplied = ananPaCalKey();
    // Build 357: a transverter's Max Power is the ceiling of the slider while
    // the transmitter is on it (the slider itself keeps its value).
    double power = static_cast<double>(clamped);
    if (const anan::Xvtr* x = ananTxXvtr())
        power = std::min(power, std::clamp(x->maxDrivePct, 0.0, 100.0));
    // ANAN fork build 841 (operator, 27.11: "I do not see the Odyssey-3's
    // power cut by half on every band but 6 m"). Build 825 only clipped the
    // byte at 130, which does nothing while the PA Level Calibration asks
    // for less (up to 51 %). The model's full scale is the base now: 130 on
    // the Odyssey-3 (255 inside the 6 m amateur band, 70 on 160 ... 20 m
    // since build 874), 255 on the others --
    // the calibration and the sliders are percent of it.
    const int fullScale = ananDriveCeiling();
    double driveF = double(fullScale) * cal / 100.0 * std::pow(power / 100.0, e);
    // ANAN fork build 840 (operator, 27.11: CW from the key is ~20 % below
    // TUNE at the same settings). In CW the radio's FPGA keyer makes the
    // carrier itself, below the full scale our TUNE tone has; Radio Setup >
    // PA Level Calibration > "CW Key" trims the drive while it does (CW, no
    // TUNE): -30 ... +30 % of the drive (+12 % = +1 dB, about +25 % power).
    if (m_ananCwTxSilent.load(std::memory_order_relaxed) && !m_tuning)
        driveF *= 1.0 + ananCwKeyTrimPercent() / 100.0;
    const int drive = static_cast<int>(std::lround(driveF));
    // Build 825: and never above it (the CW key trim could reach past it).
    setTxDriveLevel(std::clamp(drive, 0, fullScale));
}

// ANAN fork build 1072 (operator, 15.12: "not on TUNE; not below the power
// threshold; with both the power and the SWR over their thresholds, the power
// goes down to the threshold at once -- the same as setting the power slider
// to that point. Recovery: 3 seconds in a row of SWR below the threshold; a
// bad SWR, or an undefined 0.0, restarts the count"). The sliders are in
// watts (applyDrive: the PA Power Law makes the watts proportional to the
// slider), so the slider for the threshold is the slider in force scaled by
// threshold / measured watts. The operator's slider and the band's drive
// memory keep their values; applyDrive() caps the drive while it holds.
void Hl2Backend::paProtectResetWindow()
{
    m_paProtRfSinceMs = 0;
    m_paProtWinStartMs = 0;
    m_paProtSettle = false;
    m_paProtSwrSum = 0.0;
    m_paProtSwrN = 0;
    m_paProtFwdSum = 0.0;
    m_paProtFwdN = 0;
    m_paProtGoodSinceMs = 0;   // the 3 s of good SWR are counted within one over
}

// ANAN fork build 1124 (operator, 20.12, a user's log: SWR 2.26 seen at the
// over's start -- "he had 1.0" -- and two steps 50 ms apart, 100 % -> 25 % ->
// 6 %, the second on a forward-power reading that had not caught up with the
// first; the drive held at 12 of 255 for the rest of the session. "The power
// must never go below the threshold, or the protection cannot release; check
// the SWR every half second"):
//  - judged every 500 ms: the window's average SWR and its peak forward
//    power (the same peak reading as before, so voice is judged on its
//    crests), never on one reading;
//  - the first 500 ms after forward power appears in an over are not judged
//    (relays, the ATU and the PA's own start make a short SWR spike);
//  - after a step down the next 500 ms are not judged either (the meter
//    catches up), so one step lands on the threshold instead of overshooting;
//  - a step aims AT the power threshold (rounded up), never below it, and
//    while holding no further step is taken unless the power is clearly
//    above it -- so the SWR stays measurable and the release can come
//    (SWR below the limit for 3 s).
void Hl2Backend::paProtectTick(std::optional<double> swr, double fwdWatts)
{
    if (!m_keyed || m_tuning) {
        paProtectResetWindow();
        return;
    }
    auto& s = AppSettings::instance();
    const bool enabled = s.value(QStringLiteral("PaProtectEnabled"), QStringLiteral("False"))
                             .toString() == QLatin1String("True");
    if (!enabled) {
        paProtectResetWindow();
        if (m_paProtActive)
            paProtectRelease("protection switched off");
        return;
    }
    const double swrLimit = std::clamp(s.value(QStringLiteral("PaProtectSwr"), QStringLiteral("2.0"))
                                           .toDouble(), 2.0, 3.0);
    const double powerLimit = std::max(1.0, s.value(QStringLiteral("PaProtectPowerW"), QStringLiteral("10"))
                                                .toDouble());
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    constexpr qint64 kWindowMs = 500;
    // Forward power appears: from here the start-up window runs.
    if (m_paProtRfSinceMs == 0) {
        if (fwdWatts < 0.5)
            return;
        m_paProtRfSinceMs = now;
        m_paProtWinStartMs = now;
        m_paProtSettle = true;   // the over's first 500 ms of RF
        m_paProtSwrSum = 0.0;
        m_paProtSwrN = 0;
        m_paProtFwdSum = 0.0;
        m_paProtFwdN = 0;
    }
    if (swr && *swr > 0.0) {
        m_paProtSwrSum += *swr;
        ++m_paProtSwrN;
    }
    m_paProtFwdSum = std::max(m_paProtFwdSum, fwdWatts);   // the window's peak (voice: its crests)
    ++m_paProtFwdN;
    if (now - m_paProtWinStartMs < kWindowMs)
        return;
    // A window is complete.
    const bool judge = !m_paProtSettle;
    const bool swrKnown = m_paProtSwrN > 0;
    const double swrAvg = swrKnown ? m_paProtSwrSum / m_paProtSwrN : 0.0;
    const double fwdAvg = m_paProtFwdN > 0 ? m_paProtFwdSum : 0.0;   // the window's peak power
    m_paProtWinStartMs = now;
    m_paProtSettle = false;
    m_paProtSwrSum = 0.0;
    m_paProtSwrN = 0;
    m_paProtFwdSum = 0.0;
    m_paProtFwdN = 0;
    if (!judge)
        return;

    // Once holding, a little margin over the threshold, so the reading's own
    // scatter at the held power does not step it down again and again.
    const double tripWatts = m_paProtActive ? powerLimit * 1.1 : powerLimit;
    if (swrKnown && swrAvg > swrLimit && fwdAvg > tripWatts) {
        // Build 1073 (operator, 15.12: "I worry about finding the slider's
        // position right -- the slider law's calibration must count too").
        // Worked in the drive, through applyDrive()'s own law:
        //   drive(p) = full * cal * (p / 100)^e * cwTrim,  e = -log2(mid / 100)
        // (Radio Setup > PA Power Law's mid-scale point); the calibration
        // states the PA's output goes with drive^(1/e) (that is what makes the
        // watts follow the slider). So the drive for the threshold is the drive
        // in force times (threshold / measured)^e, and the slider is that
        // drive taken back through the law. The drive in force is the real
        // one: the slider as applyDrive() limits it (a transverter's Max
        // Power, the hold in force) and the byte's ceiling -- at the top of
        // the slider the law asks for more than the byte holds, and a
        // threshold reckoned from the asked-for drive would come out high.
        const int base = m_paProtActive ? std::min(m_paProtPercent, m_rfPowerPercent) : m_rfPowerPercent;
        double effective = static_cast<double>(base);
        if (const anan::Xvtr* x = ananTxXvtr())
            effective = std::min(effective, std::clamp(x->maxDrivePct, 0.0, 100.0));
        const double mid = ananPaMidDrivePercent();
        const double e = -std::log2(mid / 100.0);
        const double fullScale = static_cast<double>(ananDriveCeiling());
        double fullDrive = fullScale * ananPaCalPercent() / 100.0;   // the law at 100 %
        if (m_ananCwTxSilent.load(std::memory_order_relaxed))
            fullDrive *= 1.0 + ananCwKeyTrimPercent() / 100.0;
        int target = base;
        if (fullDrive > 0.0 && e > 0.0 && effective > 0.0) {
            const double driveNow = std::min(fullDrive * std::pow(effective / 100.0, e), fullScale);
            const double driveWanted = driveNow * std::pow(powerLimit / fwdAvg, e);
            const double slider = 100.0 * std::pow(driveWanted / fullDrive, 1.0 / e);
            // Build 1124: rounded up -- at the threshold, not under it.
            target = std::clamp(static_cast<int>(std::ceil(slider)), 1, base);
        }
        m_paProtGoodSinceMs = 0;
        if (target < base || !m_paProtActive) {
            m_paProtActive = true;
            m_paProtPercent = target;
            m_paProtSettle = true;   // build 1124: let the meter catch up first
            qCWarning(lcHl2).noquote()
                << QStringLiteral("PA protection: SWR %1 > %2 at %3 W > %4 W (500 ms window) -- "
                                  "power %5 % -> %6 % (power law mid %7 %, exponent %8)")
                       .arg(swrAvg, 0, 'f', 2).arg(swrLimit, 0, 'f', 1).arg(fwdAvg, 0, 'f', 1)
                       .arg(powerLimit, 0, 'f', 0).arg(base).arg(target)
                       .arg(mid, 0, 'f', 1).arg(e, 0, 'f', 3);
            applyDrive(m_rfPowerPercent);
            // Build 1127: the panadapters' "HIGH SWR" label.
            auto& ui = anan::AnanUiState::instance();
            ui.paProtPercent.store(target, std::memory_order_relaxed);
            ui.paProtSwrX100.store(static_cast<int>(std::lround(swrAvg * 100.0)), std::memory_order_relaxed);
            ui.paProtActive.store(true, std::memory_order_relaxed);
            ui.paProtSerial.fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }
    if (!m_paProtActive)
        return;
    if (swrKnown && swrAvg < swrLimit) {
        if (m_paProtGoodSinceMs == 0)
            m_paProtGoodSinceMs = now;
        else if (now - m_paProtGoodSinceMs >= 3000)
            paProtectRelease("SWR below the threshold for 3 s");
    } else {
        m_paProtGoodSinceMs = 0;   // bad, or undefined (no forward power)
    }
}

void Hl2Backend::paProtectRelease(const char* why)
{
    if (!m_paProtActive)
        return;
    m_paProtActive = false;
    m_paProtGoodSinceMs = 0;
    {   // build 1127: the label goes
        auto& ui = anan::AnanUiState::instance();
        ui.paProtActive.store(false, std::memory_order_relaxed);
        ui.paProtSerial.fetch_add(1, std::memory_order_relaxed);
    }
    qCWarning(lcHl2).noquote() << QStringLiteral("PA protection released (%1): power %2 %")
                                      .arg(QString::fromLatin1(why)).arg(m_rfPowerPercent);
    if (!m_tuning)
        applyDrive(m_rfPowerPercent);
}

// Build 840: Radio Setup > PA Level Calibration > CW Key, in % of the drive.
int Hl2Backend::ananCwKeyTrimPercent()
{
    return std::clamp(AppSettings::instance()
                          .value(QStringLiteral("AnanCwKeyDriveTrim"), ananCwKeyTrimDefault()).toInt(),
                      -30, 30);   // build 855: the model's default
}

// ANAN fork build 825 (operator, 27.11): on the Odyssey-3 the drive byte is
// at most 130; the full 255 only on 6 m, and only while the transmit
// frequency is inside the 6 m amateur band (of the band plan's IARU region;
// 50-54 MHz until it arrives) -- where the band's filter is in. Through a
// transverter the IF is not the 6 m band: 130. Other radios: 255.
// ANAN fork build 874 (operator, 28.11: "for the Odyssey-3, the same way for
// the low bands 160, 80, 60, 40, 30, 20: the full scale of the power 70"):
// 70 on the 160 ... 20 m bands (the band memory's buckets, 1.0 ... 15.5 MHz),
// not through a transverter (130 there, as for 6 m). The PA Level
// Calibration stays in % of the full scale (operator: keep the percents).
int Hl2Backend::ananDriveCeiling() const
{
    // ANAN fork build 1214 (operator, 29.12: "I moved this table into the
    // firmware, so take this conversion out of the Odyssey -- comment it
    // out"). The per-band ceilings (70 on 160 ... 20 m, 130 elsewhere and
    // through a transverter, 255 inside the 6 m amateur band) now live in
    // the Odyssey-3 firmware; the program sends the full scale for every
    // model. The former code is kept below, commented out.
    return 255;
    // if (m_ananModel != anan::AnanModel::Odyssey3)
    //     return 255;
    // constexpr int kOdyssey3Ceiling = 130;
    // constexpr int kOdyssey3LowBandCeiling = 70;
    // if (ananTxXvtr())
    //     return kOdyssey3Ceiling;
    // if (m_currentBandKey == QLatin1String("160m") || m_currentBandKey == QLatin1String("80m")
    //     || m_currentBandKey == QLatin1String("60m") || m_currentBandKey == QLatin1String("40m")
    //     || m_currentBandKey == QLatin1String("30m") || m_currentBandKey == QLatin1String("20m"))
    //     return kOdyssey3LowBandCeiling;
    // if (!ananOnSixMeters())
    //     return kOdyssey3Ceiling;
    // const Receiver* txRx = rx(m_txDdc);
    // const double hz = m_txWantedHz > 0.0 ? m_txWantedHz : (txRx ? txRx->sliceFreqHz : 0.0);
    // if (hz <= 0.0)
    //     return kOdyssey3Ceiling;
    // const auto [lo, hi] = txSpanHz(hz);
    // static const std::vector<std::pair<double, double>> kSixMetres = {{50'000'000, 54'000'000}};
    // const auto& bands = m_txBandsHz.empty() ? kSixMetres : m_txBandsHz;
    // for (const auto& [bLo, bHi] : bands) {
    //     if (bLo < 49'000'000 || bHi > 55'000'000)
    //         continue;   // not a 6 m allocation
    //     if (lo >= bLo - 0.5 && hi <= bHi + 0.5)
    //         return 255;
    // }
    // return kOdyssey3Ceiling;
}

double Hl2Backend::ananPaMidDrivePercent()
{
    // RadioSetupDialog's PA Power Law group writes it; 46.7 % = gamma 0.91.
    // Build 725: the Hermes-Lite 2 its own (ananPaMidDriveKey).
    return std::clamp(AppSettings::instance()
                          .value(ananPaMidDriveKey(), ananPaMidDriveDefault())
                          .toDouble(),
                      kAnanPaMidDriveMin, kAnanPaMidDriveMax);
}

QString Hl2Backend::ananPaCalPrefix()
{
    return anan::AnanUiState::instance().hermesLite ? QStringLiteral("Hl2PaCal_")
                                                    : QStringLiteral("AnanPaCal_");
}

int Hl2Backend::ananPaCalDefault()
{
    return anan::AnanUiState::instance().hermesLite ? 100 : 64;
}

int Hl2Backend::ananPaCalDefault(const QString& band)
{
    // ANAN fork build 855 (operator, 27.11: "take my calibration sliders and
    // make them the defaults for the Odyssey-3"): the operator's values, in %
    // of the Odyssey-3's full scale (130; 255 inside the 6 m amateur band).
    const auto& ui = anan::AnanUiState::instance();
    if (ui.odyssey3 && !ui.hermesLite) {
        // Build 856: the operator's current values (27.11, 21:37; build 855
        // had an older copy of the settings).
        static const QHash<QString, int> kOdyssey3 = {
            {QStringLiteral("160m"), 39}, {QStringLiteral("80m"), 34}, {QStringLiteral("60m"), 30},
            {QStringLiteral("40m"), 36},  {QStringLiteral("30m"), 40}, {QStringLiteral("20m"), 42},
            {QStringLiteral("17m"), 54},  {QStringLiteral("15m"), 72}, {QStringLiteral("12m"), 76},
            {QStringLiteral("10m"), 95},  {QStringLiteral("6m"), 99},
        };
        const auto it = kOdyssey3.constFind(band);
        if (it != kOdyssey3.constEnd())
            return it.value();
    }
    return ananPaCalDefault();
}

int Hl2Backend::ananCwKeyTrimDefault()
{
    const auto& ui = anan::AnanUiState::instance();
    return ui.odyssey3 && !ui.hermesLite ? 30 : 0;   // build 855: the operator's Odyssey-3 value
}

QString Hl2Backend::ananPaMidDriveKey()
{
    return anan::AnanUiState::instance().hermesLite ? QStringLiteral("Hl2PaMidDrivePct")
                                                    : QStringLiteral("AnanPaMidDrivePct");
}

double Hl2Backend::ananPaMidDriveDefault()
{
    return anan::AnanUiState::instance().hermesLite ? kHl2PaMidDriveDefault : kAnanPaMidDriveDefault;
}

QString Hl2Backend::ananPaCalKey() const
{
    const anan::Xvtr* x = ananTxXvtr();
    // Build 825: with the drive ceiling, so a change of it re-applies the drive.
    return m_currentBandKey + QLatin1Char(':') + QString::number(ananDriveCeiling()) + QLatin1Char(':')
         // Build 840: the CW key trim, while it is in force.
         + QString::number((m_ananCwTxSilent.load(std::memory_order_relaxed) && !m_tuning)
                               ? ananCwKeyTrimPercent() : 0) + QLatin1Char(':')
         + QString::number(ananPaCalPercent()) + QLatin1Char(':')
         + QString::number(ananPaMidDrivePercent(), 'f', 1) + QLatin1Char(':')
         + (x ? QString::number(x->index) + QLatin1Char('/') + QString::number(x->maxDrivePct, 'f', 2)
                    + QLatin1Char('/') + QString::number(x->ifMhz, 'f', 3)
              : QString());
}

int Hl2Backend::ananPaCalPercent() const
{
    // bandKeyForHz() files everything above 32 MHz as "8m": on the ANAN that
    // is 6 m.
    // Build 357: through a transverter the PA works on the IF, so it is the
    // IF band's calibration that applies (it was 6 m's, whatever the IF).
    QString key = m_currentBandKey;
    if (const Receiver* t = rx(m_txDdc)) {
        const double off = xvtrOffsetHz(t->sliceFreqHz);
        if (off != 0.0)
            key = hl2::bandKeyForHz(t->sliceFreqHz - off);
    }
    const QString band = key == QLatin1String("8m") ? QStringLiteral("6m") : key;
    return std::clamp(AppSettings::instance()
                          .value(ananPaCalPrefix() + band, ananPaCalDefault(band)).toInt(),   // builds 725, 855
                      0, 100);
}

std::pair<int, int> Hl2Backend::effectiveTxPassband(const QString& mode) const
{
    // SSB voice only: the Phone applet's TX cut is a voice control, so CW,
    // AM/FM and digital modes keep their mode passbands (digital's matches
    // what far-end decoders expect).
    const QString u = mode.toUpper();
    const bool ssbVoice = u == QLatin1String("USB") || u == QLatin1String("LSB");
    // ANAN fork build 339 (operator, 13.11: "the transmit filter too, as in
    // MicronSDR"): FreeDV on the transmitting receiver -- the band of its
    // sub-mode, not the voice passband (300..2700 cut RADE's 100..3000).
    if (ssbVoice) {
        const auto& fs = fdv::FdvState::instance();
        if (fs.sliceId >= 0 && ddcForSlice(fs.sliceId) == m_txDdc) {
            int lo = 0, hi = 0;
            fdv::fdvTxBandHz(fs.subMode, &lo, &hi);
            return {lo, hi};
        }
    }
    // Build 391: the FTX mode on the transmitting receiver -- its whole band
    // (the TX frequency of the window is anywhere in the decoders' 100 ..
    // 4000 Hz; the DIGU default would cut the upper part).
    if (m_ftxDdc >= 0 && m_ftxDdc == m_txDdc)
        return {50, 4100};
    // Build 1109: RTTY -- the mark (kMarkAudioHz) and the space up to 850 Hz
    // below it (above with REV), 250 Hz to spare: one filter for every speed,
    // shift and polarity of the pane, which change without a mode change. The
    // keyer's waveform is narrow by itself (raised-cosine shift).
    if (u == QLatin1String("RTTY"))
        return {RttyTx::kMarkAudioHz - 850 - 250, RttyTx::kMarkAudioHz + 850 + 250};
    if (m_txFilterFromOperator && ssbVoice)
        return {m_txFilterLowHz, m_txFilterHighHz};
    return defaultTxPassbandForMode(mode);
}

// Push the effective passband to the modulator and echo it upward, so the
// Phone applet shows what the modulator runs (including a restored
// passband). TransmitModel::applyChanges() does not emit
// controlRequested, so the echo cannot loop (pinned by
// transmit_model_test).
void Hl2Backend::pushTxPassband(const QString& mode)
{
    // ANAN fork build 1109: the transmitting receiver in RTTY -- the RTTY
    // waveform (RttyTx) replaces every microphone, no speech compressor /
    // leveler, and the carrier below the mark (setTxFrequency).
    {
        const bool rtty = mode.compare(QLatin1String("RTTY"), Qt::CaseInsensitive) == 0;
        if (rtty != m_rttyTxIo.load(std::memory_order_relaxed)) {
            m_rttyTxIo.store(rtty, std::memory_order_relaxed);
            RttyTx::instance().setArmed(rtty);
            qCInfo(lcHl2) << "ANAN: RTTY transmit" << (rtty ? "armed (the RTTY keyer's waveform replaces the microphone)"
                                                          : "off");
        }
        // The carrier follows the mode (into or out of RTTY); the same value
        // again otherwise.
        if (const Receiver* t = rx(m_txDdc); t && !m_keyed)
            setTxFrequency(t->sliceFreqHz);
        pushTxCompressor();
    }
    const auto [lo, hi] = effectiveTxPassband(mode);
    if (m_txDsp) {
        // Build 418: the data modes -- FreeDV or FTX on the transmitting
        // receiver, DIGU / DIGL -- transmit through a linear-phase filter
        // (see Hl2TxDsp::buildModulator); voice keeps minimum phase.
        // Build 554 (operator, 20.11: "put linear on transmit too, for all
        // modes"): every mode now. 16384 taps at 192 kHz -- 42.7 ms for each
        // TXA bandpass in circuit (one; up to three with the compressor and
        // CESSB), in the signal and in the MON.
        const bool linear = true;
        QMetaObject::invokeMethod(m_txDsp, "setLinearPhase", Qt::QueuedConnection,
            Q_ARG(bool, linear));
        QMetaObject::invokeMethod(m_txDsp, "setFilter", Qt::QueuedConnection,
            Q_ARG(double, static_cast<double>(lo)),
            Q_ARG(double, static_cast<double>(hi)));
    }
    TransmitDelta delta;
    delta.txFilterLow = lo;
    delta.txFilterHigh = hi;
    emit transmitChanged(delta);
}

// The Phone applet's TX low-cut / high-cut.
//
// eSSB works here and needs nothing special: the modulator's bandpass is
// designed per call (Hl2TxDsp::setFilter re-runs designFilters), the audio
// arriving from AudioEngine is 24 kHz so anything below ~11 kHz is
// representable, and the 255-tap Blackman prototype keeps a usable skirt across
// that range. The upper bound below is the modulator's, not the operator's
// taste: what belongs on the air is a band-plan question this layer has no
// business deciding.
void Hl2Backend::setTxFilter(int lowHz, int highHz)
{
    lowHz = std::clamp(lowHz, 0, kTxAudioMaxHz - 50);
    highHz = std::clamp(highHz, lowHz + 50, kTxAudioMaxHz);

    m_txFilterFromOperator = true;
    m_txFilterLowHz = lowHz;
    m_txFilterHighHz = highHz;

    qCInfo(lcHl2) << "HL2: TX passband set to" << lowHz << ".." << highHz << "Hz"
                  << "(operator override; mode defaults no longer apply)";

    // Through effectiveTxPassband(), so a change made in CW is remembered and
    // applied on return to SSB. Not via pushTxPassband(): an echo here would
    // snap the applet to the mode default and the next nudge would overwrite
    // the remembered pair.
    const Receiver* txRx = rx(m_txDdc);
    const QString txMode = txRx ? txRx->mode : QStringLiteral("USB");
    const auto [applyLo, applyHi] = effectiveTxPassband(txMode);
    if (m_txDsp)
        QMetaObject::invokeMethod(m_txDsp, "setFilter", Qt::QueuedConnection,
            Q_ARG(double, static_cast<double>(applyLo)),
            Q_ARG(double, static_cast<double>(applyHi)));

    // Client-authoritative state moved, so the capture half has to know — the
    // radio will never report this back, and without the hook the setting only
    // reaches disk if some OTHER setter happens to fire before the session ends.
    notifyOperatingStateChanged();
}

// The Phone applet's MIC slider (0..100) onto the modulator's linear pre-ALC
// gain. 50 is unity. Below 50: -20 dB at 0.4 dB/step; above: +40 dB at
// 0.8 dB/step (no ALC makeup gain; hl2_tx_level_policy_test pins the join).
// Applies to mic and TCI/DAX, not EngineGenerated audio (Hl2TxLevelPolicy.h).
// Level 0 mutes the mic and TCI/DAX path; it does not stop a WSPR beacon.
void Hl2Backend::setMicGain(int level)
{
    level = std::clamp(level, 0, 100);
    const bool moved = level != m_micLevel;
    m_micLevel = level;
    m_micGainIo.store(static_cast<float>(micSliderToLinear(level)), std::memory_order_relaxed);
    if (m_txEngine)
        m_txEngine->setMicGainLinear(static_cast<float>(micSliderToLinear(level)));

    const double linear = micSliderToLinear(level);

    if (m_txDsp)
        QMetaObject::invokeMethod(m_txDsp, "setMicGain", Qt::QueuedConnection,
            Q_ARG(double, linear));

    // Capture half of TxSetpoints memory; RadioModel debounces the store.
    // Only on change: setupBackend() re-asserts the level on every rebuild,
    // and an unconditional notify would write it under the next radio.
    if (moved)
        notifyOperatingStateChanged();
}

void Hl2Backend::setTxPower(int percent)
{
    // The operator's 0..100 maps onto the HL2's 0..255 drive field. The gateware
    // only decodes the top nibble, so the effective resolution is coarser than
    // this suggests — the mapping is linear in the register, NOT calibrated to
    // watts, and nothing here should imply otherwise.
    //
    // Remember the operator's drive so setTune() can drop to tune power and the
    // unkey can put this back. Recorded BEFORE the transmit gate and even while
    // tuning: a power change made mid-tune, or while TX is blocked, is still
    // what the operator wants once the carrier drops or the gate opens.
    const int clamped = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
    // OPERATOR intent only — and only on CHANGE: internal band-memory applies
    // (m_applyingBandMemory) and value-identical echoes (RadioModel's
    // connect-time power push re-asserting what we just seeded) must neither
    // claim the band nor set the baseline. Without the change-gate, the
    // connect push at the model default bootstrapped defaultPercent=100 and
    // rewrote the start band's stored drive on every reconnect
    // (PR #4619 bench + review).
    const bool operatorChange = !m_applyingBandMemory
                                && clamped != m_rfPowerPercent;
    m_rfPowerPercent = clamped;
    if (operatorChange) {
        // The operator's drive belongs to the mode group they set it on (build 451).
        if (!m_currentPowerKey.isEmpty())
            m_driveByBand.insert(m_currentPowerKey, m_rfPowerPercent);
        // The FIRST drive an operator sets becomes the radio's baseline for
        // bands never visited (PR #4619 review: nothing else can ever raise
        // the sentinel, so the unvisited-band fallback was dead and a new
        // band inherited the previous band's drive). First-set-wins so later
        // per-band tweaks don't move the baseline.
        if (m_driveDefaultPercent < 0)
            m_driveDefaultPercent = m_rfPowerPercent;
    }
    notifyOperatingStateChanged();
    if (m_tuning)
        return;   // tune power owns the drive register until the carrier drops
    if (m_rfDriveOwed && m_txTailPending)
        return;   // the tune tail is still radiating; finishTxTail() applies it
    m_rfDriveOwed = false;
    applyDrive(m_rfPowerPercent);
}

void Hl2Backend::setTxDriveLevel(int level)
{
    if (!m_metis)
        return;
    // Retained purely so the health snapshot can report what was ACTUALLY
    // written (#4912). The value went straight out over a queued invoke and was
    // kept nowhere, so nothing downstream could report the applied drive — only
    // TransmitModel's requested percent, which is the operator's ask.
    m_txDriveRegister = level;
    QMetaObject::invokeMethod(m_metis, "setTxDriveLevel", Qt::QueuedConnection,
        Q_ARG(int, level));
}

namespace {

// A restored mic level, read against the curve its document was written on.
// Absent `micLevelCurve` means curve 1 (the key postdates it); writing the
// level back stamps the curve, so migration happens once. Unknown (future)
// curves are taken as written rather than guessed.
[[nodiscard]] int migrateRestoredMicLevel(int level, const QJsonObject& txSetpoints)
{
    const QJsonValue curve = txSetpoints.value(QStringLiteral("micLevelCurve"));
    const int storedCurve = curve.toInt(0);
    if (curve.isDouble() && storedCurve > 1)
        return level;
    // Zero and negatives are not curve numbers from the future, they are a
    // damaged or hand-edited document — so they take the malformed branch and
    // SAY SO rather than silently suppressing the migration. The sibling
    // micLevel is range-validated by the caller for the same reason
    // (Principle VII); a curve that is merely unreadable must not be the one
    // field that fails quietly.
    if (!curve.isUndefined() && (!curve.isDouble() || storedCurve < 1)) {
        qCInfo(lcHl2) << "HL2: restored mic level carries a malformed curve"
                      << curve.toVariant() << "- reading it as written";
        return level;
    }
    const int migrated = AetherSDR::hl2::micLevelFromCurve1(level);
    if (migrated != level)
        qCInfo(lcHl2) << "HL2: restored mic level" << level
                      << "was stored against mic curve 1; it is"
                      << migrated << "on curve" << AetherSDR::hl2::kMicLevelCurve
                      << "- the same gain, a different position";
    return migrated;
}

// WDSP's AGC mode integer as the string the bridge and the operator use, so a
// read-back can be compared against what was asked for without the reader
// having to know WDSP's enumeration.
QString agcModeName(int wdspMode)
{
    switch (wdspMode) {
    case 0:  return QStringLiteral("off");
    case 1:  return QStringLiteral("long");
    case 2:  return QStringLiteral("slow");
    case 3:  return QStringLiteral("med");
    case 4:  return QStringLiteral("fast");
    default: return QStringLiteral("unknown(%1)").arg(wdspMode);
    }
}

}  // namespace

// What the DSP is actually configured with. See IRadioBackend::dspChains().
//
// The gather is a STATIC member taking the two lists it may read, so it has no
// `this` and cannot reach m_rx — see the declaration in the header for why that
// is the enforcement rather than a comment. dspChains() below is the one place
// that chooses what to hand it.
QVariantList Hl2Backend::gatherDspChains(const std::vector<Hl2RxDsp*>& rxDsps,
                                         Hl2TxDsp* txDsp)
{
    QVariantList chains;

    // rxDsps is the caller's snapshot, and everything below is a function of
    // it. Its callers hand it m_ioDsps — the I/O thread's own DDC-indexed list,
    // which is why the index reported here is the DDC — and never m_rx, whose
    // storage the GUI thread reallocates underneath a reader. Nothing here
    // needs Receiver in any case: every field reported comes from the DSP
    // object, which was the point of reading the DSP rather than the mirror.
    for (int i = 0; i < static_cast<int>(rxDsps.size()); ++i) {
        Hl2RxDsp* dsp = rxDsps[static_cast<std::size_t>(i)];
        QVariantMap e;
        e[QStringLiteral("chain")] = QStringLiteral("rx-wdsp");
        e[QStringLiteral("receiver")] = i;
        if (!dsp || !dsp->isConfigured()) {
            // Reported as present-but-unconfigured rather than omitted: a
            // receiver that exists with no channel behind it is exactly the
            // state worth seeing.
            e[QStringLiteral("level")] = QStringLiteral("not-configured");
            chains.append(e);
            continue;
        }
        const WdspChannel::Config* c = dsp->channelConfig();
        if (!c) {
            e[QStringLiteral("level")] = QStringLiteral("not-configured");
            chains.append(e);
            continue;
        }
        // "channel-config" and not "dsp": these are the values the channel
        // was OPENED with, after any clamping or refusal. That is one level
        // below the model and one above a query into WDSP itself, and the
        // difference decides what a mismatch proves.
        e[QStringLiteral("level")] = QStringLiteral("channel-config");
        e[QStringLiteral("inputRateHz")] = c->inputSampleRate;
        e[QStringLiteral("dspRateHz")] = c->dspSampleRate;
        e[QStringLiteral("outputRateHz")] = c->outputSampleRate;
        e[QStringLiteral("inputBlockSize")] = static_cast<int>(c->inputBlockSize);
        e[QStringLiteral("dspBlockSize")] = static_cast<int>(c->dspBlockSize);
        e[QStringLiteral("outputBlockSize")] =
            static_cast<int>(dsp->channelOutputBlockSize());
        e[QStringLiteral("filterLowHz")] = c->filterLowHz;
        e[QStringLiteral("filterHighHz")] = c->filterHighHz;
        e[QStringLiteral("agcMode")] = agcModeName(c->agcMode);
        e[QStringLiteral("agcMaxGainDb")] = c->maximumAgcGainDb;
        e[QStringLiteral("agcSlopeDb")] = c->agcSlopeDb;
        e[QStringLiteral("agcFixedGainDb")] = c->agcFixedGainDb;
        // What the channel's SPCW stage last ACCEPTED (WdspChannel stores
        // these only after WDSP took them), so a refused or never-delivered
        // APF request reads differently from an applied one.
        e[QStringLiteral("apfRun")] = c->apfEnabled;
        e[QStringLiteral("apfCenterHz")] = c->apfCenterHz;
        e[QStringLiteral("apfBandwidthHz")] = c->apfBandwidthHz;
        e[QStringLiteral("apfGain")] = c->apfGain;
        // Level 4 where it exists: these two ask WDSP itself rather than
        // reading the config, and are marked so a reader can tell.
        e[QStringLiteral("wdspNotchCount")] = dsp->wdspNotchCount();
        e[QStringLiteral("appliedNoiseBlanker")] =
            dsp->appliedNoiseBlankerEnabled();
        chains.append(e);
    }

    if (txDsp) {
        QVariantMap e;
        e[QStringLiteral("chain")] = QStringLiteral("hl2-tx");
        if (!txDsp->isConfigured()) {
            e[QStringLiteral("level")] = QStringLiteral("not-configured");
            chains.append(e);
            return chains;
        }
        const Hl2TxDsp::Config& t = txDsp->config();
        // WHICH MODULATOR THIS BINARY CARRIES. There is no runtime switch --
        // AETHER_HL2_TX_TXA decides it at compile time and the other chain is
        // not in the process -- so an operator cannot be on the wrong one. They
        // can be on the wrong BUILD, though, and a transmit report that does
        // not say which modulator produced the signal is not actionable. This
        // is what makes the build visible without making it switchable.
        e[QStringLiteral("modulator")] =
            QString::fromLatin1(Hl2TxDsp::modulatorName());
        // TXA reports the configuration accepted by WdspChannel; the phasing
        // implementation reports its local DSP configuration. Neither is RF
        // readback from the radio.
        const int txChannelId = txDsp->wdspChannelId();
        const WdspChannel::Config* channel = txDsp->channelConfig();
        e[QStringLiteral("level")] = channel ? QStringLiteral("channel-config")
                                             : QStringLiteral("dsp-config");
        if (txChannelId >= 0) {
            e[QStringLiteral("wdspChannelId")] = txChannelId;
            // Blocks the modulator could not place on the wire. NOT omitted
            // when it is zero: "no faults" and "nobody counted" must not look
            // the same, which is the whole lesson of the silent TXA failure
            // this build flag exists for.
            e[QStringLiteral("modulatorFaultBlocks")] =
                static_cast<qulonglong>(txDsp->modulatorFaultBlocks());
            e[QStringLiteral("modulatorBlocks")] =
                static_cast<qulonglong>(txDsp->modulatorBlocks());
        }
        e[QStringLiteral("inputRateHz")] = t.inputSampleRateHz;
        e[QStringLiteral("outputRateHz")] = t.outputSampleRateHz;
        e[QStringLiteral("dspBlockSize")] = channel
            ? static_cast<int>(channel->dspBlockSize) : t.dspBlockSize;
        if (channel) {
            e[QStringLiteral("inputBlockSize")] = static_cast<int>(channel->inputBlockSize);
            e[QStringLiteral("dspRateHz")] = channel->dspSampleRate;
        }
        e[QStringLiteral("filterLowHz")] = channel ? channel->filterLowHz : t.filterLowHz;
        e[QStringLiteral("filterHighHz")] = channel ? channel->filterHighHz : t.filterHighHz;
        e[QStringLiteral("alcEnabled")] = t.alcEnabled;
        e[QStringLiteral("alcTargetPeak")] = t.alcTargetPeak;
        e[QStringLiteral("alcReleaseSec")] = t.alcReleaseSec;
        e[QStringLiteral("micGainLinear")] = txDsp->micGain();
        chains.append(e);
    }
    return chains;
}

// Gathered on the I/O thread, because that is where both chains live and this
// is called from the GUI thread. Same shape as AutomationServer's
// dspSnapshotOnObjectThread(): a same-thread fast path, otherwise a blocking
// queued invocation. A failed invocation returns empty rather than a
// half-filled list — "we could not ask" and "it answered zero" must not look
// alike, which is the same rule healthSnapshot() follows.
QVariantList Hl2Backend::dspChains() const
{
    // THE ONE LINE THAT CHOOSES. m_ioDsps, never m_rx: the I/O side gets its own
    // DDC-indexed list, rebuilt by publishIoDsps() when the receiver set
    // changes, and the EP6 fan-out reads it for the same reason. Nothing in the
    // gather needs Receiver anyway — every field it reports comes from the DSP
    // object, which was the point of reading the DSP rather than the mirror.
    // ANAN-100D port: the receivers live on the I/O thread, the modulator on
    // the transmit thread -- each part is gathered on its own thread.
    if (!m_txDsp || !m_metis || !m_ioThread || !m_ioThread->isRunning()
        || !m_txThread || !m_txThread->isRunning()) {
        return {};  // no event loop can answer a blocking invocation
    }
    QVariantList rxPart, txPart;
    const bool onIo = QThread::currentThread() == m_ioThread;
    const bool onTx = QThread::currentThread() == m_txThread;
    bool rxOk = true, txOk = true;
    if (onIo)
        rxPart = gatherDspChains(m_ioDsps, nullptr);
    else
        rxOk = QMetaObject::invokeMethod(
            m_metis, [this, &rxPart]() { rxPart = gatherDspChains(m_ioDsps, nullptr); },
            Qt::BlockingQueuedConnection);
    if (onTx)
        txPart = gatherDspChains({}, m_txDsp);
    else
        txOk = QMetaObject::invokeMethod(
            m_txDsp, [this, &txPart]() { txPart = gatherDspChains({}, m_txDsp); },
            Qt::BlockingQueuedConnection);
    if (!rxOk || !txOk)
        return {};
    rxPart.append(txPart);
    return rxPart;
}

void Hl2Backend::invokeExtension(const QString& ns, const QString& verb, quint64 requestId,
                                 const QVariant& arg)
{
    if (ns == QLatin1String("hl2")) {
        // Build 222 (a user: TCI control works, the skimmer gets no I/Q): the
        // I/Q of one receiver to TCI. arg: {slice, channel, rate, on}. The tap
        // itself lives on the I/O thread, next to the samples.
        // Build 223: the amateur bands of the band plan, as [low, high] Hz pairs.
        if (verb == QLatin1String("tx.bands")) {
            const QVariantMap m = arg.toMap();
            std::vector<std::pair<double, double>> bands;
            for (const QVariant& v : m.value(QStringLiteral("bands")).toList()) {
                const QVariantList pair = v.toList();
                if (pair.size() == 2 && pair[1].toDouble() > pair[0].toDouble())
                    bands.emplace_back(pair[0].toDouble(), pair[1].toDouble());
            }
            m_txBandsHz = std::move(bands);
            m_txBandPlanName = m.value(QStringLiteral("plan")).toString();
            QStringList text;
            for (const auto& [lo, hi] : m_txBandsHz)
                text << QStringLiteral("%1-%2").arg(lo / 1e6, 0, 'f', 4).arg(hi / 1e6, 0, 'f', 4);
            updateCwBandInhibit();
            qCInfo(lcHl2).noquote() << "ANAN: transmit allowed in" << m_txBandsHz.size()
                                    << "amateur band(s) of the band plan" << m_txBandPlanName << "(MHz):" << text.join(QLatin1Char(' '));
            if (requestId != 0)
                emit extensionResult(requestId, QVariant(true));
            return;
        }
        if (verb == QLatin1String("drm")) {
            drmCommand(arg.toMap());
            if (requestId != 0)
                emit extensionResult(requestId, QVariant(true));
            return;
        }
        // ANAN fork build 372 (operator, 13.11: "after a drag the missing part
        // of the waterfall is added ~300 ms after the button is released, and
        // everything twitches then"). The log showed why: under Center Lock
        // the drag tuned the receiver step by step, but NOT ONE of its pan
        // centres reached this backend -- the view here stayed where the drag
        // began (no spectrum or waterfall for the part dragged in), until the
        // lock re-centred it a second after the release (one move of the whole
        // distance). The two halves went by separate routes above the backend
        // (tune; pan centre) and the second was lost there. One verb, one
        // step: the receiver to its frequency and the view to its centre.
        if (verb == QLatin1String("anan.lockdrag")) {
            const QVariantMap m = arg.toMap();
            const int ddc = ddcForSlice(m.value(QStringLiteral("slice")).toInt());
            const double tuneHz = m.value(QStringLiteral("tuneHz")).toDouble();
            const double centerHz = m.value(QStringLiteral("centerHz")).toDouble();
            const auto* ids = m_ids.byDdc(ddc);
            const bool ok = ids && rx(ddc) && tuneHz > 0.0 && centerHz > 0.0;
            if (ok) {
                const QString panId = ids->panId;
                const int uiNumber = ids->uiNumber;
                // Build 653: the view first (the NCO with its lead, the
                // average shifted), then the receiver inside it -- the other
                // order let the receiver's tune recentre the NCO and drop the
                // whole average (see setSliceFrequency).
                m_lockDragStep = true;
                setPanCenter(panId, std::round(centerHz), PanCenterIntent::Drag);
                setSliceFrequency(uiNumber, std::round(tuneHz));
                m_lockDragStep = false;
                // The last step of the drag: bring the view inside the clean
                // part of the band now, not on the 400 ms timer -- the one
                // retune a drag may need happens with the release.
                if (m.value(QStringLiteral("final")).toBool()) {
                    if (m_panSettleTimer)
                        m_panSettleTimer->stop();
                    settlePanViews();
                }
            }
            if (requestId != 0) {
                if (ok)
                    emit extensionResult(requestId, QVariant(true));
                else
                    emit extensionError(requestId, QStringLiteral("no such receiver"));
            }
            return;
        }
        // Build 470: SPLIT on / off for one receiver ({slice, on, freqHz}).
        if (verb == QLatin1String("anan.split")) {
            const QVariantMap m = arg.toMap();
            if (m.value(QStringLiteral("on")).toBool())
                splitOn(m.value(QStringLiteral("slice")).toInt(),
                        m.value(QStringLiteral("freqHz")).toDouble());
            else   // {slice}: that receiver's; without it: all
                splitOff(m.contains(QStringLiteral("slice")) ? m.value(QStringLiteral("slice")).toInt() : -1,
                         "operator");
            if (requestId != 0)
                emit extensionResult(requestId, QVariant(m_splits[0].on || m_splits[1].on));
            return;
        }
        // ANAN fork build 587: WDSP's NR2 (EMNR) of one receiver, as Thetis
        // runs it. arg: {slice, on, gainMethod, npeMethod, ae, position,
        // post2Run, post2Factor, post2Nlevel, post2Taper, post2Rate}. A sub
        // receiver follows its main one (Hl2RxDsp::setEmnr).
        if (verb == QLatin1String("anan.emnr")) {
            const QVariantMap m = arg.toMap();
            const int ddc = ddcForSlice(m.value(QStringLiteral("slice")).toInt());
            Receiver* r = rx(ddc);
            if (r && r->dsp)
                QMetaObject::invokeMethod(r->dsp, "setEmnr", Qt::QueuedConnection, Q_ARG(QVariantMap, m));
            if (requestId != 0) {
                if (r)
                    emit extensionResult(requestId, QVariant(true));
                else
                    emit extensionError(requestId, QStringLiteral("no such receiver"));
            }
            return;
        }
        // ANAN fork build 1243: the Recorder's Listen (LocalWavPlayer's
        // route). "anan.preview" arg: bool -- the receivers held as on
        // transmit, or back; "anan.previewpcm" arg: QByteArray of 24 kHz
        // stereo float. Build 1244 (operator, 02.01: "the recording must not
        // go through any receiver processing"): here only for the radio's
        // codec, straight (the I/O codec mixer's FIFO, or the direct forward),
        // at the codec level; the computer's copy is added after AetherRX in
        // AudioEngine (pushPostChainPreview).
        if (verb == QLatin1String("anan.preview")) {
            const bool on = arg.toBool();
            m_previewHoldIo.store(on, std::memory_order_relaxed);
            if (m_audioMixer) {
                m_audioMixer->setPreviewHold(on);
                if (on)
                    m_audioMixer->flushAll();   // no receiver tail after the start
            }
            {
                std::lock_guard<std::mutex> lock(m_codecMixMutex);
                m_previewFifo.clear();
                m_previewPrimed = false;
            }
            qCInfo(lcHl2) << "ANAN: Recorder Listen" << (on ? "start, receivers held" : "end");
            if (requestId != 0)
                emit extensionResult(requestId, QVariant(true));
            return;
        }
        if (verb == QLatin1String("anan.previewpcm")) {
            const QByteArray bytes = arg.toByteArray();
            const std::size_t n = (static_cast<std::size_t>(bytes.size()) / sizeof(float)) & ~std::size_t{1};
            if (n < 2)
                return;
            const auto* f = reinterpret_cast<const float*>(bytes.constData());
            bool ioMix = false;
            {
                std::lock_guard<std::mutex> lock(m_codecMixMutex);
                ioMix = m_codecMixParams.active;
                if (ioMix) {
                    for (std::size_t i = 0; i + 1 < n; i += 2)
                        m_previewFifo.push_back(f[i]);
                    constexpr std::size_t kMax = 24000;   // 1 s
                    while (m_previewFifo.size() > kMax)
                        m_previewFifo.pop_front();
                }
            }
            if (!ioMix && m_audioThreadActive && m_audioMixer) {
                std::vector<float> block(n);
                std::memcpy(block.data(), bytes.constData(), n * sizeof(float));
                QMetaObject::invokeMethod(m_audioMixer, [mixer = m_audioMixer, block = std::move(block)] {
                    mixer->codecOnly(block);
                }, Qt::QueuedConnection);
            }
            return;
        }
        // ANAN fork build 1230: the FM applet -- its options are in
        // AppSettings already; this pushes them at once. arg: {tone1750}.
        if (verb == QLatin1String("anan.fm")) {
            const QVariantMap m = arg.toMap();
            if (m.contains(QStringLiteral("tone1750")))
                m_fm1750 = m.value(QStringLiteral("tone1750")).toBool();
            ananPushFm();
            if (requestId != 0)
                emit extensionResult(requestId, QVariant(true));
            return;
        }
        // ANAN fork build 1204: WDSP 2.11's NNR with a CW model in one
        // receiver's WDSP chain. arg: {slice, on, slot (2 / 3), maskFloor}.
        // A sub receiver follows its main one (Hl2RxDsp::setNnrCw).
        if (verb == QLatin1String("anan.nnrcw")) {
            const QVariantMap m = arg.toMap();
            const int ddc = ddcForSlice(m.value(QStringLiteral("slice")).toInt());
            Receiver* r = rx(ddc);
            if (r && r->dsp)
                QMetaObject::invokeMethod(r->dsp, "setNnrCw", Qt::QueuedConnection, Q_ARG(QVariantMap, m));
            if (requestId != 0) {
                if (r)
                    emit extensionResult(requestId, QVariant(true));
                else
                    emit extensionError(requestId, QStringLiteral("no such receiver"));
            }
            return;
        }
        // ANAN fork build 591: a receiver's own NNR / DFNR (Hl2AudioMixer).
        // arg: {slice, method "NNR" / "DFNR" / "", nnr*, dfnr*}.
        if (verb == QLatin1String("anan.rxnr")) {
            const QVariantMap m = arg.toMap();
            const int ddc = ddcForSlice(m.value(QStringLiteral("slice")).toInt());
            if (ddc >= 0 && ddc < Hl2AudioMixer::kMaxReceivers && m_audioMixer) {
                Hl2AudioMixer::RxNrConfig c;
                const QString method = m.value(QStringLiteral("method")).toString();
                c.method = method == QLatin1String("NNR")    ? Hl2AudioMixer::RxNrConfig::Nnr
                         : method == QLatin1String("DFNR")   ? Hl2AudioMixer::RxNrConfig::Dfnr
                                                             : Hl2AudioMixer::RxNrConfig::None;
                c.stereo = ddc < 6 && anan::AnanUiState::instance().binaural[ddc];
                c.nnrStrength = m.value(QStringLiteral("nnrStrength"), c.nnrStrength).toInt();
                c.nnrModel = m.value(QStringLiteral("nnrModel"), c.nnrModel).toInt();
                c.nnrAlpha = m.value(QStringLiteral("nnrAlpha"), c.nnrAlpha).toDouble();
                c.nnrKnee = m.value(QStringLiteral("nnrKnee"), c.nnrKnee).toDouble();
                c.nnrTau = m.value(QStringLiteral("nnrTau"), c.nnrTau).toDouble();
                c.nnrMaxGain = m.value(QStringLiteral("nnrMaxGain"), c.nnrMaxGain).toDouble();
                c.nnrAttackMs = m.value(QStringLiteral("nnrAttackMs"), c.nnrAttackMs).toDouble();
                c.nnrReleaseMs = m.value(QStringLiteral("nnrReleaseMs"), c.nnrReleaseMs).toDouble();
                c.dfnrAttenDb = m.value(QStringLiteral("dfnrAttenDb"), c.dfnrAttenDb).toFloat();
                c.dfnrBeta = m.value(QStringLiteral("dfnrBeta"), c.dfnrBeta).toFloat();
                m_audioMixer->setRxNr(ddc, c);
            }
            if (requestId != 0) {
                if (ddc >= 0)
                    emit extensionResult(requestId, QVariant(true));
                else
                    emit extensionError(requestId, QStringLiteral("no such receiver"));
            }
            return;
        }
        // Build 326: CTUN OFF for one receiver (TCI "Center Lock when I/Q").
        if (verb == QLatin1String("anan.ctun")) {
            const QVariantMap m = arg.toMap();
            const int ddc = ddcForSlice(m.value(QStringLiteral("slice")).toInt());
            Receiver* r = rx(ddc);
            const bool on = m.value(QStringLiteral("on")).toBool();
            if (r && r->ctunOff != on) {
                r->ctunOff = on;
                qCInfo(lcHl2) << "ANAN: CTUN" << (on ? "off (filter centred, the receiver NCO follows the tune)"
                                                     : "on (normal)")
                              << "for receiver" << ddc + 1;
                if (on)
                    ctunCenter(ddc);
                notifyOperatingStateChanged();
            }
            if (requestId != 0) {
                if (r)
                    emit extensionResult(requestId, QVariant(true));
                else
                    emit extensionError(requestId, QStringLiteral("no such receiver"));
            }
            return;
        }
        if (verb == QLatin1String("tci.iq")) {
            const QVariantMap m = arg.toMap();
            const int ddc = ddcForSlice(m.value(QStringLiteral("slice")).toInt());
            const int channel = m.value(QStringLiteral("on")).toBool() ? m.value(QStringLiteral("channel")).toInt() : 0;
            const int rate = m.value(QStringLiteral("rate")).toInt();
            const bool ok = ddc >= 0 && ddc < static_cast<int>(kTciIqTaps) && (channel == 0 || rate > 0);
            if (ok) {
                m_tciIqInRateHz.store(m_sampleRateHz, std::memory_order_relaxed);
                auto apply = [this, ddc, channel, rate] {
                    TciIqTap& t = m_tciTaps[static_cast<std::size_t>(ddc)];
                    t.channel = channel;
                    t.outRate = rate;
                    t.rs.configure(0, 0);   // reconfigured on the first block
                    t.pending.clear();
                    t.phase = 0.0;
                };
                if (m_metis && m_ioThread && m_ioThread->isRunning() && QThread::currentThread() != m_ioThread)
                    QMetaObject::invokeMethod(m_metis, apply, Qt::QueuedConnection);
                else
                    apply();
                qCInfo(lcHl2) << "ANAN: TCI I/Q" << (channel ? "on" : "off") << "for receiver" << ddc + 1
                              << "channel" << channel << "at" << rate << "Hz, DDC" << m_sampleRateHz << "Hz";
            }
            if (requestId != 0) {
                if (ok)
                    emit extensionResult(requestId, QVariant(true));
                else
                    emit extensionError(requestId, QStringLiteral("no such receiver"));
            }
            return;
        }
        // ANAN-100D port: the DDC rate, from the pan's rate buttons. A pan
        // bandwidth request is a display zoom now (setPanBandwidth), so the
        // rate needs its own verb. The zoom resets to the full new rate.
        if (verb == QLatin1String("anan.rate")) {
            for (Receiver& r : m_rx) {
                r.zoomViewHz = 0.0;
                applyZoomFftSize(r);
            }
            applyPanBandwidth(arg.toDouble());
            emitAllPanState();
            for (const auto& ids : m_ids.all())   // build 226: the zoom floor follows the rate
                // Build 243: the upper limit stays the widest rate; capping it at
                // the rate just set disabled [+] after one step.
                emit panBandwidthLimitsChanged(ids.panId, ananMinViewHz() / 1.0e6,
                                               static_cast<double>(widestRateForReceiversHz()) / 1.0e6);
            if (requestId != 0)
                emit extensionResult(requestId, QVariant(m_sampleRateHz));
            return;
        }
        // Manual frequency calibration. Completes LOCALLY — unlike the Flex
        // tuner/amp verbs this namespace is modelled on, there is no device
        // round trip to await: the correction is a host-side scalar and the
        // radio is never asked about it. So the reply is emitted synchronously
        // rather than fabricated later.
        if (verb == QLatin1String("freqcal.set")) {
            // REFUSED UNDER A LOCKED REFERENCE, not silently clamped to zero.
            // §4 asks for the control to be disabled; a caller that reaches the
            // verb anyway — the bridge, a client that missed the state — gets
            // told why rather than getting a success it did not receive. The
            // dialog dims the control for the same reason, but the dialog is
            // not the authority on this and must not be the only guard.
            if (m_hw.cl1RefClock && Hl2FreqCal::clampPpb(arg.toInt()) != 0) {
                if (requestId != 0) {
                    emit extensionError(requestId,
                        QStringLiteral("freqcal: the radio is locked to an external 10 MHz "
                                       "reference at CL1, which already removes the crystal's "
                                       "error — a manual correction would reintroduce it. "
                                       "Clear the CL1 setting on the HL2 Hardware page first."));
                }
                return;
            }
            applyFreqCalPpb(arg.toInt(), /*persist=*/true);
            if (requestId != 0)
                emit extensionResult(requestId, QVariant(m_freqCalPpb));
            return;
        }
        // Live trim: apply and re-push, but do NOT touch the settings store.
        // Trim auto-repeats at 120 ms and AppSettings::save() is a full
        // non-atomic file write, so persisting every repeat would hammer the
        // store eight times a second. The UI commits once on button release.
        if (verb == QLatin1String("freqcal.set_live")) {
            // Same gate as freqcal.set. A live trim under a locked reference is
            // the same error arriving 120 ms at a time.
            if (m_hw.cl1RefClock && Hl2FreqCal::clampPpb(arg.toInt()) != 0) {
                if (requestId != 0) {
                    emit extensionError(requestId,
                        QStringLiteral("freqcal: locked to the external reference at CL1"));
                }
                return;
            }
            applyFreqCalPpb(arg.toInt(), /*persist=*/false);
            if (requestId != 0)
                emit extensionResult(requestId, QVariant(m_freqCalPpb));
            return;
        }
        // WHICH HL2 THIS IS. Completes locally, exactly like the
        // calibration verbs above and for the same reason: nothing in
        // Protocol 1 reads any of these back, so a device round trip to await
        // would be a confirmation the wire cannot give. What the radio DOES
        // with them is visible on the air, not in a reply.
        if (verb == QLatin1String("hw.get")) {
            if (requestId != 0) {
                QVariantMap hwReply{
                    {QStringLiteral("codec"), static_cast<int>(m_hw.codec)},
                    {QStringLiteral("ditherBit"), m_hw.ditherBit},
                    // The intent AND the wire value. No variant overrides the
                    // operator any more (Hl2HardwareOptions::ditherBitOnWire),
                    // so the two agree today — reported as a pair anyway so a
                    // caller reads the wire from the field that names it, and
                    // a future override cannot change this reply's meaning
                    // without changing its shape.
                    {QStringLiteral("ditherBitOnWire"), m_hw.ditherBitOnWire()},
                    {QStringLiteral("randomBit"), m_hw.randomBit},
                    {QStringLiteral("filterBoard"), static_cast<int>(m_hw.filterBoard)},
                    {QStringLiteral("n2adrHpf"), m_hw.n2adrHpf},
                    {QStringLiteral("cl1RefClock"), m_hw.cl1RefClock},
                    {QStringLiteral("atuGateware"), m_hw.atuGateware},
                    {QStringLiteral("speakerLevelPercent"), m_hw.speakerLevelPercent},
                };
                hwReply.insert(ananHwFields());
                hwReply.insert(QStringLiteral("hl2Options"), hl2Options());   // build 726
                emit extensionResult(requestId, hwReply);
            }
            return;
        }
        if (verb == QLatin1String("hw.set")) {
            const QVariantMap in = arg.toMap();
            // Build 726: the Hermes Lite settings, alone.
            if (in.contains(QStringLiteral("hl2Options"))) {
                applyHl2Options(in.value(QStringLiteral("hl2Options")).toMap());
                if (requestId != 0) {
                    QVariantMap r = ananHwFields();
                    r.insert(QStringLiteral("hl2Options"), hl2Options());
                    emit extensionResult(requestId, r);
                }
                return;
            }
            // PARTIAL BY DESIGN: a caller sets the one field it cares about and
            // every absent key keeps its current value. Defaulting an absent
            // key to false instead would let a bridge command that meant to
            // change the filter board silently switch off the operator's codec.
            Hl2HardwareOptions next = m_hw;
            const auto boolOr = [&in](const char* key, bool current) {
                const auto it = in.constFind(QLatin1String(key));
                return it == in.constEnd() ? current : it->toBool();
            };
            if (in.contains(QStringLiteral("codec"))) {
                next.codec = Hl2HardwareOptions::clampCodec(
                    in.value(QStringLiteral("codec")).toInt());
                // A board change re-seeds the dither bit, because 0x00[11] means
                // band volts on a bare HL2 and a loudspeaker on codec boards.
                // Done here, not in the dialog, so bridge callers get the same
                // rule and the dialog needs no vendor(hl2) header. An explicit
                // ditherBit in the same call still wins (boolOr() below).
                if (next.codec != m_hw.codec) {
                    next.ditherBit = Hl2HardwareOptions::ditherBitOnCodecChange(
                        next.codec, m_hw.ditherBit);
                }
            }
            if (in.contains(QStringLiteral("filterBoard")))
                next.filterBoard = Hl2HardwareOptions::clampFilterBoard(
                    in.value(QStringLiteral("filterBoard")).toInt());
            next.ditherBit   = boolOr("ditherBit", next.ditherBit);
            next.randomBit   = boolOr("randomBit", next.randomBit);
            next.n2adrHpf    = boolOr("n2adrHpf", next.n2adrHpf);
            next.cl1RefClock = boolOr("cl1RefClock", next.cl1RefClock);
            next.atuGateware = boolOr("atuGateware", next.atuGateware);
            if (in.contains(QStringLiteral("speakerLevelPercent")))
                next.speakerLevelPercent = Hl2HardwareOptions::clampSpeakerLevel(
                    in.value(QStringLiteral("speakerLevelPercent")).toInt());
            applyHardwareOptions(next, /*persist=*/true);
            applyAnanHwFields(in);
            if (requestId != 0) {
                QVariantMap hwReply{
                    {QStringLiteral("codec"), static_cast<int>(m_hw.codec)},
                    {QStringLiteral("ditherBit"), m_hw.ditherBit},
                    {QStringLiteral("ditherBitOnWire"), m_hw.ditherBitOnWire()},
                    {QStringLiteral("randomBit"), m_hw.randomBit},
                    {QStringLiteral("filterBoard"), static_cast<int>(m_hw.filterBoard)},
                    {QStringLiteral("n2adrHpf"), m_hw.n2adrHpf},
                    {QStringLiteral("cl1RefClock"), m_hw.cl1RefClock},
                    {QStringLiteral("atuGateware"), m_hw.atuGateware},
                    {QStringLiteral("speakerLevelPercent"), m_hw.speakerLevelPercent},
                };
                hwReply.insert(ananHwFields());
                emit extensionResult(requestId, hwReply);
            }
            return;
        }
        if (verb == QLatin1String("freqcal.measure")) {   // build 633
            freqCalStart(requestId, arg.toMap().value(QStringLiteral("refHz")).toDouble());
            return;
        }
        if (verb == QLatin1String("freqcal.get")) {
            if (requestId != 0) {
                emit extensionResult(requestId, QVariantMap{
                    {QStringLiteral("ppb"), m_freqCalPpb},
                    {QStringLiteral("effectiveClockHz"),
                     Hl2FreqCal::effectiveClockHz(m_freqCalPpb, Hl2FreqCal::kAnanClockHz)},
                    {QStringLiteral("scale"), m_freqCalScale},
                    // Whether a manual correction is allowed at all right now.
                    // Reported HERE rather than left for the caller to derive
                    // from hw.get, so that a client reading the calibration
                    // state gets the reason it is refused in the same answer as
                    // the value — see §4 and freqcal.set below.
                    {QStringLiteral("externalReference"), m_hw.cl1RefClock},
                });
            }
            return;
        }
        // Wideband bandscope (EP 0x04): a diagnostic with no UI or setting, off
        // again at next connect; the only caller is the bridge's `bandscope`
        // verb (the auto RF gain loop starts the gate itself, in
        // applyBandscopeForAutoGain). This starts MetisClient's duty-cycle gate,
        // not the raw stream: one 2048-sample block per period, 12 datagrams/s,
        // 0.11 Mbit/s (3.3 Mbit/s ungated; see setBandscopeEnabled in
        // MetisClient.h). Completes locally: Protocol 1 never reads the run byte
        // back.
        if (verb == QLatin1String("bandscope.enable")) {
            // Refused while disconnected, and REPORTED as refused: MetisClient
            // ignores a run byte with no stream behind it, so echoing the
            // request back would be this side inventing a state the radio was
            // never told about.
            const bool on = arg.toBool() && m_connected;
            // Not mirrored here: the health row follows LinkCounters (what
            // MetisClient has). An explicit operator action takes ownership
            // from the auto-gain loop in both directions; see
            // applyBandscopeForAutoGain.
            m_bandscopeOwnedByAutoGain = false;
            QMetaObject::invokeMethod(m_metis, "setBandscopeEnabled",
                                      Qt::QueuedConnection, Q_ARG(bool, on));
            if (requestId != 0) {
                emit extensionResult(requestId, QVariantMap{
                    {QStringLiteral("enabled"), on},
                });
            }
            return;
        }
        // One wideband frame on demand: the only request/reply verb here,
        // since the radio must arm a cycle to produce the block. On demand
        // rather than continuous because a permanent consumer's load on the
        // hl2-io thread is unmeasured; one frame costs ~13 ms of wide_spectrum.
        if (verb == QLatin1String("bandscope.frame")) {
            if (requestId == 0) {
                // Nothing to send the samples to. Refusing is the honest
                // answer: the alternative is putting a block on the wire and
                // throwing it away.
                return;
            }
            if (!m_connected) {
                emit extensionError(requestId,
                                    QStringLiteral("Not connected to a radio."));
                return;
            }
            if (m_bandscopeFrameRequest != 0) {
                // One outstanding at a time. The second caller is told so
                // rather than silently inheriting the first one's frame.
                emit extensionError(
                    requestId,
                    QStringLiteral("A bandscope frame is already pending."));
                return;
            }
            m_bandscopeFrameRequest = requestId;
            QMetaObject::invokeMethod(m_metis, "requestBandscopeFrame",
                                      Qt::QueuedConnection);
            return;
        }
        // The IO board's input pins, ATU state, fault code and firmware major,
        // read from the board over I2C2. A device round trip, like
        // bandscope.frame; MetisClient answers every request.
        if (verb == QLatin1String("ioboard.status")) {
            if (requestId == 0) {
                return;
            }
            if (!m_connected) {
                emit extensionError(requestId,
                                    QStringLiteral("Not connected to a radio."));
                return;
            }
            if (m_ioBoardStatusRequest != 0) {
                emit extensionError(
                    requestId, QStringLiteral("An IO board read is already pending."));
                return;
            }
            m_ioBoardStatusRequest = requestId;
            QMetaObject::invokeMethod(m_metis, "requestIoBoardStatus",
                                      Qt::QueuedConnection);
            return;
        }
        // Noise-blanker READBACK, per receiver. Exists because the bridge's
        // `get dsp` reports the SLICE MODEL's nb flag, which is set the moment
        // the operator clicks and says nothing about whether the intent reached
        // the DSP. On a radio whose blanker is a host-side stage with no wire
        // traffic to capture, that gap is the whole difficulty of proving the
        // feature: a backend that dropped the verb entirely would still report
        // nb=true. This answers from the backend's own state instead.
        if (verb == QLatin1String("nb.get")) {
            if (requestId != 0) {
                QVariantList rxList;
                for (std::size_t i = 0; i < m_rx.size(); ++i) {
                    const Receiver& r = m_rx[i];
                    const auto* ids = m_ids.byDdc(static_cast<int>(i));
                    // `on`/`level` are what the DSP has applied (Hl2RxDsp's
                    // atomics), not the request in r.nbKind; requestedOn/
                    // requestedLevel are reported alongside so a mismatch shows.
                    // No chain means `on` is false.
                    const WdspChannel::NoiseBlanker appliedKind =
                        r.dsp ? r.dsp->appliedNoiseBlankerKind()
                              : WdspChannel::NoiseBlanker::Off;
                    const bool appliedOn = appliedKind != WdspChannel::NoiseBlanker::Off;
                    const int appliedLevel =
                        r.dsp ? r.dsp->appliedNoiseBlankerLevel() : 0;
                    const WdspChannel::NoiseBlankerFill appliedFill =
                        r.dsp ? r.dsp->appliedNoiseBlankerFill()
                              : WdspChannel::NoiseBlankerFill::Zero;
                    rxList.append(QVariantMap{
                        {QStringLiteral("ddc"), static_cast<int>(i)},
                        {QStringLiteral("panId"), ids ? ids->panId : QString()},
                        // `on` first and unchanged: it is what existing scripts
                        // read. `kind` is the same fact with NB2 in it.
                        {QStringLiteral("on"), appliedOn},
                        {QStringLiteral("kind"), static_cast<int>(appliedKind)},
                        {QStringLiteral("level"), appliedLevel},
                        {QStringLiteral("fill"), static_cast<int>(appliedFill)},
                        {QStringLiteral("requestedOn"),
                         r.nbKind != AetherSDR::NoiseBlankerKind::Off},
                        {QStringLiteral("requestedKind"), static_cast<int>(r.nbKind)},
                        {QStringLiteral("requestedLevel"), r.nbLevel},
                        {QStringLiteral("requestedFill"), static_cast<int>(r.nbFill)},
                        {QStringLiteral("hasChain"), r.dsp != nullptr},
                        // The value the APPLIED level became inside WDSP. Now a
                        // real assertion rather than f(x) == f(x): it is
                        // computed from the level the DSP took, so a request
                        // that never crossed the seam shows a threshold that
                        // does not match the requested level.
                        {QStringLiteral("threshold"),
                         WdspChannel::noiseBlankerThresholdForLevel(appliedLevel)},
                    });
                }
                emit extensionResult(requestId, QVariantMap{
                    {QStringLiteral("receivers"), rxList},
                });
            }
            return;
        }
    }
    // No other HL2 extension verbs; honor the async contract without hanging.
    if (requestId != 0)
        emit extensionError(requestId, QStringLiteral("hl2: no extension verbs implemented"));
}

namespace {
// The control law's reason enum in the operator's words. Kept here rather than
// in the policy header so the header stays free of anything presentational --
// it has no Qt and no strings, and a health row is not a control decision.
const char* autoGainReasonText(AetherSDR::hl2::AutoGainReason r)
{
    using R = AetherSDR::hl2::AutoGainReason;
    switch (r) {
    case R::Disarmed:       return "off";
    case R::Warmup:         return "warming up";
    case R::Keyed:          return "held — transmitting";
    case R::UnkeyHoldoff:   return "held — settling after unkey";
    case R::Void:           return "waiting — too few observations";
    case R::Stale:          return "held — no observations (is the radio streaming?)";
    case R::Cooldown:       return "clipping — waiting out the attack cooldown";
    case R::AttackHot:      return "reducing gain — clipping most of the time";
    case R::AttackMarginal: return "reducing gain — clipping occasionally";
    case R::AtFloor:        return "AT FLOOR and still clipping";
    case R::Dwell:          return "clean — waiting before giving gain back";
    case R::ReleaseHold:    return "clean — holding at this band's known limit";
    // The two the wideband reading adds, and they are deliberately different
    // sentences: one is a measurement that said no, the other is no
    // measurement at all, and an operator can act on the second (is the
    // bandscope running?) but not on the first.
    case R::HeadroomHold:   return "clean — not enough measured headroom for a step";
    case R::HeadroomAbsent: return "held — no wideband headroom reading";
    case R::Release:        return "giving gain back";
    case R::Idle:           return "clean — nothing held";
    }
    return "unknown";
}
}  // namespace

// RFC #5535's visibility condition, published. Emitted from the two places the
// inputs move -- the 10 Hz telemetry window and the control tick -- and gated on
// CHANGE, because an indicator that repaints at 10 Hz forever is a distraction
// rather than a signal, and a screen reader driven at that rate is unusable.
void Hl2Backend::publishFrontEndOverload()
{
    AetherSDR::FrontEndOverload s;

    // LEVEL, from the family's own classifier rather than a second opinion.
    // Hl2AutoGainPolicy already decides what "clipping occasionally" means on
    // this front end, and two thresholds for one question is how a readout and
    // a regulator end up disagreeing in front of an operator.
    using W = AetherSDR::hl2::AutoGainWindow;
    const W w = AetherSDR::hl2::classifyWindow(
        m_adcWindowSamples, m_adcOverloadWindowSamples, m_autoGainConfig);
    switch (w) {
    case W::Void:     s.level = AetherSDR::FrontEndLevel::Unobserved; break;
    case W::Clean:    s.level = AetherSDR::FrontEndLevel::Clean;      break;
    case W::Marginal: s.level = AetherSDR::FrontEndLevel::Marginal;   break;
    case W::Hot:      s.level = AetherSDR::FrontEndLevel::Hot;        break;
    }

    // AT FLOOR OUTRANKS THE WINDOW. Still clipping with the loop as deep as it
    // is allowed to go is the one state no amount of gain management fixes, and
    // it must not read as an ordinary Hot window that the regulator is busy
    // handling -- it is precisely the case where it cannot.
    if (m_autoGainReason == AetherSDR::hl2::AutoGainReason::AtFloor) {
        s.level = AetherSDR::FrontEndLevel::AtFloor;
    }

    s.autoArmed = m_autoRfGainEnabled;
    s.autoOffsetDb = m_autoGainState.offsetDb;
    s.reason = QString::fromUtf8(autoGainReasonText(m_autoGainReason));

    if (s == m_lastFrontEndOverload) {
        return;
    }
    m_lastFrontEndOverload = s;
    emit frontEndOverloadChanged(s);
}


IRadioBackend::HealthSnapshot Hl2Backend::healthSnapshot() const
{
    return healthSnapshot(hl2::steadyNowNs());
}

IRadioBackend::HealthSnapshot Hl2Backend::healthSnapshot(std::int64_t nowNs) const
{
    HealthSnapshot h;
    auto put = [&h](const char* key, const QString& label, const QVariant& v) {
        const QString k = QString::fromLatin1(key);
        h.order.append(k);
        h.labels.insert(k, label);
        // An INVALID variant is left out of `values` on purpose: that is what
        // renders as "not reported". Writing a zero here instead would turn
        // "this radio never told us its FIFO depth" into "the FIFO is empty",
        // which is the single most misleading thing a health readout can do.
        if (v.isValid())
            h.values.insert(k, v);
    };
    auto section = [&h](const char* key, const QString& title) {
        h.sections.insert(QString::fromLatin1(key), title);
    };
    // std::optional -> QVariant, preserving "not seen yet" as an invalid variant.
    auto opt = [](const auto& o) -> QVariant {
        return o ? QVariant(*o) : QVariant();
    };


    // In-band readings only. AutomationServer::doHealth() merges these over
    // Hl2TelemetryService's stream-free rows, in-band winning (10 Hz vs 1-2 Hz),
    // so the stream-free rows still work with no backend. m_telemetry is never
    // cleared, so these rows report nothing (invalid variants, omitted from
    // `values`) unless the link is Streaming; zeros would erase the poller's.
    static const Hl2Telemetry kNoInBandReadings{};
    const bool inBandLive = telemetryLinkState() == Hl2LinkState::Streaming;
    const Hl2Telemetry& t = inBandLive ? m_telemetry : kNoInBandReadings;

    section("connected", QStringLiteral("Radio"));
    put("connected", QStringLiteral("Connected"), m_connected);
    put("model", QStringLiteral("Model"), radioDisplayName());
    // From EP6 RADDR 0, C4[7:0]. This is the GATEWARE's firmware revision as
    // the running radio reports it — not the version string the discovery reply
    // carried, which is only ever seen by the radio picker before connecting.
    put("firmwareVersion", QStringLiteral("Firmware version"),
        opt(t.firmwareVersion));

    section("adcOverload", QStringLiteral("Converter"));
    // The two ADC readings side by side; they disagree by design. Pre-DDC sees
    // the whole converter, post-DDC sees one slice, so a quiet slice can hide a
    // saturating converter. Neither is calibrated and they share no scale; only
    // the pairing is meaningful. Display only; reasoning in Hl2AdcPairing.h.
    // Uses `t`, so the flag is absent unless the link is Streaming (#5414).
    put("adcOverload", QStringLiteral("ADC overload (pre-DDC, 0–38.4 MHz)"),
        opt(t.adcOverload));
    // Per receiver, because the post-DDC half of the pairing is per SLICE: two
    // receivers on different bands get two different answers from one converter
    // flag, which is the multi-slice form of the same disagreement.
    for (const auto& ids : m_ids.all()) {
        const Receiver* r = rx(ids.ddcIndex);
        // `!r` is a receiver that does not exist; a receiver with no DSP chain
        // is one between rebuilds, and that is "not reported", not "not there".
        // Dropping its rows would take their labels with them — the sibling
        // loop below guards on `!r` alone and the noise-blanker extension verb
        // reports `hasChain: false` rather than omitting, for the same reason.
        if (!r)
            continue;
        const QString suffix = m_ids.size() > 1
                                   ? QStringLiteral(" (RX%1)").arg(ids.uiNumber + 1)
                                   : QString();
        // ABSENT UNTIL A BLOCK HAS BEEN PROCESSED, which is HealthSnapshot's
        // "absent means not reported" contract doing work no default could:
        // 0.00 dBFS in particular would read as a hard clip.
        const std::optional<double> peak =
            r->dsp ? r->dsp->adcPeakDbfs() : std::nullopt;
        const bool realPeak = peak && hl2::adcMeterReadingIsReal(*peak);
        put(QStringLiteral("adcSlicePeakDbfs%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("ADC peak, post-DDC slice (uncalibrated dBFS)") + suffix,
            realPeak ? QVariant(QString::number(*peak, 'f', 2)) : QVariant());
        // How old that reading is. It STOPS ADVANCING while transmitting — the
        // receive chain is clocked with silence there, so Hl2RxDsp deliberately
        // holds the last receive value rather than measuring our own mute — and
        // it stops advancing again if the IQ stream stalls. Without an age on
        // it, a frozen number reads as a current one. The pairing row below
        // does not merely display this age, it is GATED on it: see
        // kSliceStaleMs. Row and gate share this one value, taken at `nowNs`.
        const std::optional<std::int64_t> ago =
            r->dsp ? hl2::slicePeakAgeMs(r->dsp->adcPeakObservedAtNs(), nowNs)
                   : std::nullopt;
        put(QStringLiteral("adcSliceObservedAgoMs%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("Post-DDC slice peak observed (ms ago)") + suffix,
            ago ? QVariant(static_cast<qulonglong>(*ago)) : QVariant());
        // The pairing as one sentence. Two liveness gates, because `peak` is
        // held through transmit while adcOverload keeps moving. The sampling
        // gate (SliceSamplingGate) catches key-down at once and only reopens
        // on a peak stamped after the resume request; the age gate
        // (kSliceStaleMs) catches stalls and rebuilds. See Hl2AdcPairing.h.
        // NaN is the don't-care because 0.0 dBFS is a real reading.
        const hl2::AdcPairing verdict =
            hl2::adcPairing(realPeak,
                            realPeak ? *peak : std::numeric_limits<double>::quiet_NaN(),
                            hl2::slicePeakIsCurrent(ago),
                            m_sliceSampling.applied(
                                r->dsp ? r->dsp->adcPeakObservedAtNs() : 0),
                            t.adcOverload.has_value(),
                            t.adcOverload.value_or(false));
        const QString headroom =
            realPeak ? QString::number(hl2::sliceHeadroomDb(*peak), 'f', 1) : QString();
        // A slice peak can sit ABOVE wire full scale — I and Q each at +-1 puts
        // the magnitude at sqrt(2), about +3 dB — and "within -1.5 dB of full
        // scale" is not a sentence. Say what is actually true instead.
        const bool overFullScale = realPeak && hl2::sliceHeadroomDb(*peak) < 0.0;
        QVariant pairing;
        switch (verdict) {
        case hl2::AdcPairing::Unknown:
            break;   // one side has not reported; renders as "not reported"
        case hl2::AdcPairing::BothClear:
            pairing = QStringLiteral(
                          "agree — no converter overload, slice %1 dB below full scale")
                          .arg(headroom);
            break;
        case hl2::AdcPairing::ConverterOnly:
            pairing = QStringLiteral(
                          "DISAGREE — converter overloading while this slice sits %1 dB "
                          "below full scale; the signal doing it is elsewhere in "
                          "0–38.4 MHz")
                          .arg(headroom);
            break;
        case hl2::AdcPairing::SliceOnly:
            pairing = overFullScale
                          ? QStringLiteral(
                                "DISAGREE — slice above full scale, converter not "
                                "overloading; the level is arriving through the DDC, "
                                "not at the front end")
                          : QStringLiteral(
                                "DISAGREE — slice within %1 dB of full scale, converter "
                                "not overloading; the level is arriving through the "
                                "DDC, not at the front end")
                                .arg(headroom);
            break;
        case hl2::AdcPairing::BothHot:
            pairing = overFullScale
                          ? QStringLiteral(
                                "agree — converter overloading and the slice is above "
                                "full scale; the strong signal is in this slice")
                          : QStringLiteral(
                                "agree — converter overloading and the slice is within "
                                "%1 dB of full scale; the strong signal is in this "
                                "slice")
                                .arg(headroom);
            break;
        }
        put(QStringLiteral("adcPairing%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("Pre-DDC vs post-DDC") + suffix, pairing);
    }
    // THE VALUE ON THE WIRE. Kept under its original key because that is what
    // this row has always meant — what the AD9866 is running — and because a
    // reader that wanted the operator's stored number would be reaching for the
    // wrong one either way. The two rows below say which is which, and while no
    // automatic control is armed all three agree.
    put("lnaGainDb", QStringLiteral("LNA gain (dB)"), lnaEffectiveDb());
    put("lnaBaselineDb", QStringLiteral("LNA baseline (dB, operator)"), m_lnaGainDb);
    put("lnaAutoOffsetDb", QStringLiteral("LNA auto offset (dB below baseline)"),
        m_lnaAutoOffsetDb);
    // Clip rate with its denominator: the single overload bit is sampled at
    // 10 Hz from a flag cycling up to ~190 Hz, so it is nearly a coin toss.
    // The percentage is absent when the window had too few observations. The
    // gateware clears this counter only in the EP6 response cycle, so the rows
    // go quiet when streaming stops; "observed" gives the last window's age.
    put("adcClipWindowSamples", QStringLiteral("ADC observations (last window)"),
        m_adcWindowSamples > 0 ? QVariant(m_adcWindowSamples) : QVariant());
    put("adcClipWindowOverload", QStringLiteral("ADC clipped observations (last window)"),
        m_adcWindowSamples > 0 ? QVariant(m_adcOverloadWindowSamples) : QVariant());
    {
        const auto pct = AetherSDR::hl2::adcClipRatePercent(
            m_adcWindowSamples, m_adcOverloadWindowSamples, kAdcMinWindowSamples);
        put("adcClipWindowPct", QStringLiteral("ADC clip rate (last window, %)"),
            pct ? QVariant(*pct) : QVariant());
    }
    put("adcClipWindowMs", QStringLiteral("Window length (ms)"),
        m_adcWindowMs > 0 ? QVariant(m_adcWindowMs) : QVariant());
    put("adcClipTotalSamples", QStringLiteral("ADC observations (since connect)"),
        m_adcTotalSamples > 0 ? QVariant(m_adcTotalSamples) : QVariant());
    put("adcClipTotalOverload", QStringLiteral("ADC clipped observations (since connect)"),
        m_adcTotalSamples > 0 ? QVariant(m_adcTotalOverloadSamples) : QVariant());
    {
        // Deliberately computed through the SAME function as the window row,
        // so the two can never disagree about what a rate is or when there
        // isn't one. int is safe: the totals are clamped into it only for the
        // ratio, and a session would need billions of observations to matter.
        const auto pct = AetherSDR::hl2::adcClipRatePercent(
            static_cast<int>(m_adcTotalSamples > 1'000'000'000u
                                 ? 1'000'000'000u : m_adcTotalSamples),
            static_cast<int>(m_adcTotalOverloadSamples > 1'000'000'000u
                                 ? 1'000'000'000u : m_adcTotalOverloadSamples),
            kAdcMinWindowSamples);
        put("adcClipSessionPct", QStringLiteral("ADC clip rate (since connect, %)"),
            pct ? QVariant(*pct) : QVariant());
    }
    put("adcObservedMsAgo", QStringLiteral("ADC last observed (ms ago)"),
        m_adcWindowClock.isValid() ? QVariant(qint64(m_adcWindowClock.elapsed()))
                                   : QVariant());
    put("autoRfGain", QStringLiteral("Auto RF gain"), m_autoRfGainEnabled);
    put("autoRfGainFloorDb", QStringLiteral("Auto RF gain floor (dB below baseline)"),
        m_autoGainConfig.maxOffsetDb);
    // WHICH LAW, not which numbers. The rows above show what the loop is doing;
    // this one shows which controller is doing it, and without it a bench
    // reading a trace has no way to tell a slow ramp from a failed probe.
    put("autoRfGainMode", QStringLiteral("Auto RF gain mode"), m_autoGainMode);
    put("autoRfGainProbeIntervalMs",
        QStringLiteral("Auto RF gain probe interval (ms, 0 = not probing)"),
        m_autoGainConfig.probeConfirmMs > 0
            ? QVariant(qint64(m_autoGainState.dwellRequiredMs > 0
                                  ? m_autoGainState.dwellRequiredMs
                                  : m_autoGainConfig.releaseDwellMs))
            : QVariant(qint64(0)));
    // What the loop is doing THIS INSTANT, in the operator's words rather than
    // the enum's. Reported even while disarmed, because "disarmed" is the
    // answer to "why is nothing happening" as much as "stale" is.
    put("autoRfGainState", QStringLiteral("Auto RF gain state"),
        QString::fromLatin1(autoGainReasonText(m_autoGainReason)));

    // ---- WHAT THE LOOP IS RELEASING AGAINST ----
    //
    // Three rows, and together they answer "why has it not given my gain back"
    // in a way neither the state string nor the raw headroom row can alone.
    //
    // ABSENT WHEN THE LAW DOES NOT USE IT. A loop running "ramp", "probe" or
    // "binary" releases on the clip flag alone, and showing a headroom
    // requirement beside it would describe a rule that is not in force.
    if (m_autoGainConfig.requireHeadroomToRelease) {
        const AetherSDR::hl2::HeadroomObservation h =
            AetherSDR::hl2::bandscopeHeadroom(m_bandscopeBlock,
                                              bandscopeBlockAgeMs());
        // How much room the step needs: the step, plus the gate's sampling
        // bias, plus the configured margin. This is the number the reading is
        // actually compared against, so publishing it saves an operator from
        // doing the arithmetic in their head against three other rows.
        put("autoRfGainReleaseNeedsDb",
            QStringLiteral("Auto RF gain: headroom needed to release (dB)"),
            QString::number(m_autoGainConfig.releaseStepDb
                                + m_autoGainConfig.headroomBiasDb
                                + m_autoGainConfig.releaseHeadroomMarginDb,
                            'f', 2));
        // And how much of that requirement is the duty cycle's bias budget
        // rather than the step -- which is the part that looks arbitrary until
        // it is named.
        put("autoRfGainHeadroomBiasDb",
            QStringLiteral("Auto RF gain: gated-peak bias budgeted (dB)"),
            QString::number(m_autoGainConfig.headroomBiasDb, 'f', 2));
        // ABSENT, not zero, when there is no current reading. Zero headroom is
        // an instruction to attenuate; no reading is an instruction to wait,
        // and rendering the second as the first would be the worst available
        // mistake on this row.
        put("autoRfGainHeadroomDb",
            QStringLiteral("Auto RF gain: measured headroom (dB below clip)"),
            h.isMeasurement() ? QVariant(QString::number(h.headroomDb, 'f', 2))
                              : QVariant());
    }

    section("txInhibited", QStringLiteral("Transmit"));
    // The register bit is ACTIVE LOW and MetisProtocol already decodes it, so
    // what is shown here is the plain-language sense: true means transmit is
    // being held off. Displaying the raw bit would read exactly backwards.
    put("txInhibited", QStringLiteral("TX inhibited"), opt(t.txInhibited));
    // A plain bool, so unlike every field above it has no "not reported"
    // value of its own: blanking `t` would publish false, and false WINS the
    // merge and would overwrite the poller's fresh PTT with a claim that the
    // radio is unkeyed. So the absence is spelled here instead.
    put("ptt", QStringLiteral("PTT (radio)"), inBandLive ? QVariant(t.ptt) : QVariant());
    put("keyed", QStringLiteral("Keyed (app)"), m_keyed);
    put("tuning", QStringLiteral("Tune carrier"), m_tuning);
    // The FPGA's transmit sample buffer. The oracle calls its depth "the most
    // important number in the protocol"; the gateware at 883a338 does not send
    // a depth. It sends the TOP 7 BITS of the fill level and one fault flag
    // (fifos.v:100-110) — so this reads as a level out of 127, not a count, and
    // the label says so rather than inviting the reader to treat 64 as samples.
    // Rising means we are sending faster than the radio consumes; falling is an
    // impending underrun. See MetisProtocol.cpp's apply() for the full layout
    // and for what the previous three rows here got wrong.
    put("txFifoFillMsbs", QStringLiteral("TX FIFO fill (0-127, coarse)"),
        opt(t.txFifoFillMsbs));
    // ONE bit for TWO faults: ran empty, or writes blocked after filling. The
    // gateware does not distinguish them, so this must not be split into an
    // underflow row and an overflow row — the two rows that stood here reported
    // opposite faults for the same flag depending on fill-level bit 6.
    put("txFifoRecovery", QStringLiteral("TX pacing fault (under OR overrun)"),
        opt(t.txFifoRecovery));

    // Drive requested vs written (#4912): applyDrive()'s TX gate forces the
    // register to 0 while the percent reads back unchanged. The raw register
    // is shown too because the gateware decodes only the top nibble, so 100
    // percents map onto 16 drive steps.
    put("rfPowerPercent", QStringLiteral("Drive requested (0-100)"), m_rfPowerPercent);
    // Absent until first write, per this section's "never told" convention — a
    // 0 here would read as "the radio was commanded to zero drive".
    put("txDriveRegister", QStringLiteral("Drive written (raw 0-255)"),
        m_txDriveRegister >= 0 ? QVariant(m_txDriveRegister) : QVariant());
    // Reported from the GATE, not from an observation of it acting. Latching this
    // inside applyDrive() looked equivalent and was not: finishDspSetup() seeds the
    // register with a direct setTxDriveLevel(0) that never goes through applyDrive(),
    // so a TX-blocked session where nobody touched the drive slider read
    // "rfPowerPercent: 100, txDriveRegister: 0, txDriveGated: false" — the row
    // positively denying responsibility for the exact divergence it exists to
    // explain. The gate is a session property, so it is always knowable.
    put("txDriveGated", QStringLiteral("Drive held at 0 by the TX gate"), !m_txAllowed);

    // The voice chain as the modulator runs it, read from this backend rather
    // than TransmitModel, so request and applied value can be compared.
    section("micLevel", QStringLiteral("Transmit voice chain"));
    put("micLevel", QStringLiteral("Mic slider (0-100, 50 = unity)"), m_micLevel);
    // NUMERIC ON EVERY PATH. An earlier revision reported the string "muted"
    // here at slider 0 and a number everywhere else, which reads fine in the
    // dialog and breaks the bridge: `health` serialises this row straight to
    // JSON, so any script comparing it changes type underneath itself at
    // exactly the value most likely to be under a microscope. The mute is a
    // separate FACT, not a gain — micSliderToLinear() short-circuits to 0.0
    // rather than resolving the -20 dB this mapping would otherwise give it —
    // so it is reported as its own row rather than smuggled into this one's
    // type.
    put("micGainDb", QStringLiteral("Mic gain requested (dB, continuous mapping)"),
        micSliderToGainDb(m_micLevel));
    put("micMuted", QStringLiteral("Mic muted (slider at 0)"), m_micLevel == 0);
    // THE ROW THAT WOULD HAVE CAUGHT THE ORIGINAL BUG. Echoed by the modulator,
    // so it stays absent — "not reported" — if the push never arrived, however
    // confidently the row above claims a value.
    //
    // It is what the modulator HOLDS, which is not always what it APPLIES: on an
    // engine-generated over processAudioBlock() substitutes 1.0 and this value
    // sits unused. txAudioSource below is how a reader tells which happened.
    put("micGainAppliedLinear", QStringLiteral("Mic gain at the modulator (linear)"),
        std::isnan(m_appliedMicGainLinear) ? QVariant()
                                           : QVariant(m_appliedMicGainLinear));
    // Which levelling rule this transmission took: engine audio bypasses the
    // mic slider. Sticky per transmission (cleared on each key edge in
    // setKeying()), so a mixed over reports "mic+engine".
    put("txAudioSource", QStringLiteral("Audio source this over (mic slider applies?)"),
        [this]() -> QVariant {
            QStringList carried;
            if (m_txAudioEngineGenerated)
                carried << QStringLiteral("engine-generated (slider bypassed)");
            if (m_txAudioClientLeveled)
                carried << QStringLiteral("client-leveled (slider applies)");
            // Neither sticky flag set, but audio did arrive: the mic path is the
            // only remaining producer, so name it rather than reporting nothing.
            if (carried.isEmpty() && m_txMicPeakMaxDbfs > -139.0f)
                carried << QStringLiteral("microphone (slider applies)");
            // Nothing at all this over — absent, not a guess.
            if (carried.isEmpty())
                return QVariant();
            return carried.join(QStringLiteral(" + "));
        }());
    // Peak mic level for the CURRENT transmission, reset at each key. Compared
    // against the ALC target below, these two rows are the whole "why did I go
    // out quiet" diagnosis: the ALC only reduces, so this peak IS the on-air
    // level up to the target, and a peak well under it means nothing lifted it
    // and the answer is mic gain.
    put("txMicPeakDbfs", QStringLiteral("Mic peak this over (dBFS)"),
        m_txMicPeakMaxDbfs > -139.0f ? QVariant(m_txMicPeakMaxDbfs) : QVariant());
    // The configured target, read from the modulator rather than a default
    // Config. Applies to every path: the ALC only reduces, with its ceiling at
    // unity.
    put("alcTargetPeak",
        QStringLiteral("ALC target peak (linear, all paths)"),
        m_alcTargetPeak);
    put("alcGainDb", QStringLiteral("ALC gain applied (dB)"),
        std::isnan(m_alcGainDb) ? QVariant() : QVariant(m_alcGainDb));
    put("alcPeakDbfs", QStringLiteral("Post-ALC peak (dBFS)"),
        std::isnan(m_alcPeakDbfs) ? QVariant() : QVariant(m_alcPeakDbfs));
    // The passband the modulator is running RIGHT NOW, which on any mode other
    // than SSB voice is NOT the operator's stored pair — effectiveTxPassband()
    // deliberately declines to apply a voice setting to CW or the digital modes.
    // Reporting the stored pair here would explain nothing on exactly the modes
    // where the two disagree.
    {
        const Receiver* txRx = rx(m_txDdc);
        const QString txMode = txRx ? txRx->mode : QStringLiteral("USB");
        const auto [lo, hi] = effectiveTxPassband(txMode);
        put("txPassbandHz", QStringLiteral("TX passband in use (Hz)"),
            QStringLiteral("%1 .. %2").arg(lo).arg(hi));
        put("txPassbandFromOperator", QStringLiteral("TX passband is an operator override"),
            m_txFilterFromOperator);
    }

    section("temperatureC", QStringLiteral("Analog / thermal"));
    // `inBandLive`, like every row around it. m_paTempC is a SMOOTHED value
    // with no age of its own: publishTelemetry() sets m_havePaTemp and nothing
    // ever clears it, so without this gate the one row a human actually reads
    // would keep showing a figure from a stream that stopped minutes ago while
    // temperatureRaw beside it correctly reported nothing and yielded to the
    // poller. The telemetrySource row two sections down already reasons this
    // way — "we hold one forever" — and this row was the exception
    // (aethersdr-agent, #5642 review).
    put("temperatureC", QStringLiteral("PA temperature (°C)"),
        (inBandLive && m_havePaTemp) ? QVariant(m_paTempC) : QVariant());
    put("temperatureRaw", QStringLiteral("Temperature (raw counts)"),
        opt(t.temperatureRaw));
    put("biasCurrentRaw", QStringLiteral("PA bias current (raw counts)"),
        opt(t.biasCurrentRaw));

    section("forwardPowerRaw", QStringLiteral("Directional coupler (uncalibrated)"));
    put("forwardPowerRaw", QStringLiteral("Forward (raw counts)"),
        opt(t.forwardPowerRaw));
    put("forwardPowerW", QStringLiteral("Forward (W, approx — instantaneous)"),
        t.forwardPowerRaw
            ? QVariant(couplerWatts(*t.forwardPowerRaw)) : QVariant());
    // The held value driving FWDPWR, beside its instantaneous source: a wide
    // gap on SSB shows envelope peaks being missed; held above instantaneous
    // on TUNE would mean the release inflates. Gated on the same optional so
    // the pair is absent together. Display hold only (#4912): assert on
    // forwardPowerW, not this.
    put("forwardPowerPeakW",
        QStringLiteral("Forward (W, approx — peak HOLD, display only)"),
        t.forwardPowerRaw ? QVariant(m_fwdPeakWatts) : QVariant());
    // Responses the peak window skipped (isNonMeasurementRaddr1). A few per
    // key-on is what gateware 74.2 does; a count rising all the time means the
    // temperature word reads 0 and the peak hold runs on the last value only.
    // Absent until a RADDR-1 response arrived, so 0 is a reading.
    put("forwardPowerSkippedTotal",
        QStringLiteral("Forward responses skipped, not measurements (since connect)"),
        m_fwdTotalResponses > 0 ? QVariant(m_fwdTotalSkipped) : QVariant());
    put("reversePowerRaw", QStringLiteral("Reverse (raw counts)"),
        opt(t.reversePowerRaw));
    put("reversePowerW", QStringLiteral("Reverse (W, approx)"),
        t.reversePowerRaw
            ? QVariant(couplerRevWatts(*t.reversePowerRaw)) : QVariant());
    // SWR from linearized counts (#4578), absent below kMinForwardCountsForSwr
    // like the TX:SWR meter, where the ratio would be noise.
    {
        QVariant swr;
        if (t.forwardPowerRaw && t.reversePowerRaw
            && *t.forwardPowerRaw >= kMinForwardCountsForSwr) {
            if (const auto v = couplerSwr(*t.forwardPowerRaw,
                                          *t.reversePowerRaw))
                swr = *v;
        }
        put("swr", QStringLiteral("SWR"), swr);
    }

    // Telemetry attribution. Published here and winning the merge over
    // Hl2TelemetryService's same key, so both inputs must be asked here
    // (the service is injected for that), or `port-1025` would be
    // unreachable whenever a backend exists. Decided by the shared
    // hl2TelemetrySource() policy.
    section("telemetrySource", QStringLiteral("Telemetry source"));
    put("telemetrySource", QStringLiteral("Source"),
        hl2TelemetrySource(m_connected,
                           // Not "we hold a temperature reading" — we hold one
                           // forever. Whether the in-band path is DELIVERING.
                           /*haveInBand=*/inBandLive && t.temperatureRaw.has_value(),
                           /*haveStreamFree=*/m_telemetryService
                               && m_telemetryService->lastReply().has_value()));

    section("bandFilter", QStringLiteral("Front end"));
    put("bandFilter", QStringLiteral("J16 filter byte"),
        (m_ocFilterByte >= 0 && m_ocFilterByte <= 0x7F)
            ? QVariant(QString::asprintf("0x%02X — %s", m_ocFilterByte,
                       ocFilterName(static_cast<std::uint8_t>(m_ocFilterByte))))
            : QVariant());
    // Per receiver, because "the slice frequency" stops being a single value.
    // When the receivers span bands the filter byte above reads as a bypass, and
    // these are the numbers that explain why.
    for (const auto& ids : m_ids.all()) {
        const Receiver* r = rx(ids.ddcIndex);
        if (!r)
            continue;
        const QString suffix = m_ids.size() > 1
                                   ? QStringLiteral(" (RX%1)").arg(ids.uiNumber + 1)
                                   : QString();
        put(QStringLiteral("rxFrequencyHz%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("Slice frequency (Hz)") + suffix,
            static_cast<qulonglong>(r->sliceFreqHz < 0 ? 0 : r->sliceFreqHz));
        put(QStringLiteral("ncoHz%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("DDC / pan centre (Hz)") + suffix,
            static_cast<qulonglong>(r->ncoHz < 0 ? 0 : r->ncoHz));
    }

    section("sampleRateHz", QStringLiteral("Link"));
    put("receivers", QStringLiteral("Active receivers"), m_ids.size());
    put("sampleRateHz", QStringLiteral("IQ sample rate (Hz)"), m_sampleRateHz);
    // The link budget this configuration actually consumes. Dropped packets
    // below are the symptom; this is the cause, and having both side by side is
    // what turns "the audio sounds wrong" into a diagnosis (oracle §6).
    put("ep6MbitPerSec", QStringLiteral("EP6 wire rate (Mbit/s)"),
        QString::number(ep6BitsPerSecond(m_sampleRateHz, m_ids.empty() ? 1 : m_ids.size())
                            / 1.0e6, 'f', 1));
    // Cumulative EP6 sequence gaps. The oracle is blunt that UDP loss on a
    // marginal link is the most common cause of "the audio sounds wrong", so
    // this is the first number to look at when it does.
    put("droppedPackets", QStringLiteral("Dropped EP6 packets"),
        static_cast<qulonglong>(m_drops));
    // Silence-watchdog recovery record: MetisClient re-sends the run command on
    // EP6 silence before declaring the link down, and a recovery that works is
    // visible nowhere else. Read together: attempts climbing while completions
    // do not means the re-send is not fixing the real fault.
    put("silenceRecoveryAttempts", QStringLiteral("EP6 silence recoveries attempted"),
        static_cast<qulonglong>(m_silenceRecoveryAttempts));
    put("silenceRecoveriesCompleted", QStringLiteral("EP6 silence recoveries completed"),
        static_cast<qulonglong>(m_silenceRecoveriesCompleted));
    // Partial FFT windows discarded at discontinuities, including accepted
    // rewinds and duplicates. Poll each DSP's atomic like the ADC peak rows;
    // its lifetime is protected by the GUI-owned receiver list.
    for (const auto& ids : m_ids.all()) {
        const Receiver* r = rx(ids.ddcIndex);
        // Guarded on `!r` alone, like the sibling loops: a receiver with no DSP
        // chain is one between rebuilds, and that is "not reported" rather than
        // a zero that would read as "the panadapter is clean".
        if (!r)
            continue;
        const QString suffix = m_ids.size() > 1
                                   ? QStringLiteral(" (RX%1)").arg(ids.uiNumber + 1)
                                   : QString();
        put(QStringLiteral("spectrumGapDiscards%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("Panadapter frames discarded at a sequence gap") + suffix,
            r->dsp ? QVariant(static_cast<qulonglong>(r->dsp->spectrumGapDiscards()))
                   : QVariant());
    }
    // The wideband bandscope. Reported unconditionally rather than only when it
    // is on, because "off" is the answer the reader of a health dialog needs
    // first — an absent row would leave "is this costing me link budget?"
    // unanswered rather than answered "no".
    put("bandscopeEnabled", QStringLiteral("Wideband bandscope (EP4)"),
        m_bandscopeEnabled);
    put("ep4Packets", QStringLiteral("Bandscope packets"),
        static_cast<qulonglong>(m_ep4Packets));
    put("ep4Drops", QStringLiteral("Dropped EP4 packets"),
        static_cast<qulonglong>(m_ep4Drops));
    // Kept apart from the drops above, not folded in. Exactly one rewind is
    // expected per stream start — the gateware re-aligns ep4_seq_no's low two
    // bits while the capture FIFO fills — and none after it. Inside a counter
    // that is supposed to read zero, a second one would be invisible.
    put("ep4Rewinds", QStringLiteral("EP4 sequence rewinds"),
        static_cast<qulonglong>(m_ep4Rewinds));
    // Bandscope gate health. Accepted blocks != ep4Packets/4 (most packets are
    // armed, flushed or trailing). Non-zero timeouts do not by themselves mean
    // the radio ignored the run byte: check bandscopeGuardMs's assumptions first
    // (sample-clocked arming delay; EP4 rate at 2 and 4+ receivers unmeasured).
    put("bandscopeBlocks", QStringLiteral("Bandscope blocks accepted"),
        static_cast<qulonglong>(m_ep4Blocks));
    put("bandscopeTimeouts", QStringLiteral("Bandscope block timeouts"),
        static_cast<qulonglong>(m_ep4Timeouts));

    // Headroom rows: always put(), with an invalid variant until a block has
    // arrived, so rows keep their place and read "not reported" (0.00 dBFS
    // would look like a clip). Uncalibrated, pre-DDC AD9866 levels, comparable
    // only with the gateware's clip/good-level flags. Display only.
    //
    // Per-receiver WDSP rows: blocks the DSP refused (WdspChannel::ProcessResult).
    // Underruns are separate because they are normal (fexchange2 returns -2 when
    // the async output has nothing ready). Machine form: Hl2RxDsp::processTally().
    bool dspSectionOpen = false;
    for (const auto& ids : m_ids.all()) {
        const Receiver* r = rx(ids.ddcIndex);
        // Heading attached to the FIRST key actually emitted, not to a
        // guessed "dspBlocks0": with no receivers this loop emits nothing,
        // and a heading keyed to a row that was never put() is a section
        // title with no section under it.
        if (!dspSectionOpen) {
            section(QStringLiteral("dspBlocks%1").arg(ids.uiNumber).toUtf8().constData(),
                    QStringLiteral("Receive DSP"));
            dspSectionOpen = true;
        }
        const QString suffix = m_ids.size() > 1
                                   ? QStringLiteral(" (RX%1)").arg(ids.uiNumber + 1)
                                   : QString();
        const WdspProcessTally::Counts tally =
            r && r->dsp ? r->dsp->processTally() : WdspProcessTally::Counts{};
        const bool seen = tally.blocks() > 0;
        put(QStringLiteral("dspBlocks%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("DSP blocks processed") + suffix,
            seen ? QVariant(static_cast<qulonglong>(tally.blocks())) : QVariant());
        put(QStringLiteral("dspUnderruns%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("DSP pipeline underruns (normal)") + suffix,
            seen ? QVariant(static_cast<qulonglong>(tally.underrun)) : QVariant());
        // ONE ROW, NAMING THE KINDS, rather than four rows of mostly zeros.
        // Which kind it is changes the diagnosis completely -- an allocation
        // on the real-time path is a code defect, a `Busy` is a lost control
        // race, an engine error is WDSP refusing the data -- so the kinds
        // cannot be summed away; but three of the four are zero on every
        // radio that has ever worked, and four permanently-zero rows per
        // receiver is how a dialog stops being read.
        QString faults;
        if (tally.faults() == 0) {
            faults = QStringLiteral("none");
        } else {
            QStringList parts;
            if (tally.allocationViolation)
                parts << QStringLiteral("allocation on the real-time path %1")
                             .arg(tally.allocationViolation);
            if (tally.engineError)
                parts << QStringLiteral("WDSP engine error %1").arg(tally.engineError);
            if (tally.invalidBuffer)
                parts << QStringLiteral("invalid buffer geometry %1")
                             .arg(tally.invalidBuffer);
            if (tally.busy)
                parts << QStringLiteral("busy %1").arg(tally.busy);
            faults = QStringLiteral("%1 - %2")
                         .arg(tally.faults())
                         .arg(parts.join(QStringLiteral(", ")));
        }
        put(QStringLiteral("dspProcessFaults%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("DSP processing faults") + suffix,
            seen ? QVariant(faults) : QVariant());
        // The fault total as a number, so the bridge's `health` verb can
        // threshold it without parsing the prose row above. One row, not one
        // per kind.
        put(QStringLiteral("dspFaultCount%1").arg(ids.uiNumber).toUtf8().constData(),
            QStringLiteral("DSP processing faults (count)") + suffix,
            seen ? QVariant(static_cast<qulonglong>(tally.faults())) : QVariant());
    }

    // WITH the clip flag, not with the link counters. These are the AD9866's
    // own scale and their entire justification is that they are commensurable
    // with adcOverload, which sits under "Converter" — reporting them under
    // "Link", where the last section marker left them, put the two at opposite
    // ends of the dialog. (PR #5650 review round 3.)
    section("adcPeakDbfs", QStringLiteral("Converter"));
    // `haveObservation`: a block has ever arrived. `haveBlock`: the newest is
    // still current (kHeadroomMaxAgeMs, shared with the auto-gain loop). Level
    // rows go absent once the EP4 stream stops, including during transmit
    // (MetisClient::bandscopeInterlocked()); adcObservedAgoMs says which silence.
    const std::int64_t blockAgeMs = bandscopeBlockAgeMs();
    const bool haveObservation = m_bandscopeBlock.samples > 0;
    const bool haveBlock =
        AetherSDR::hl2::bandscopeBlockIsCurrent(m_bandscopeBlock, blockAgeMs);
    const double peak = haveBlock ? m_bandscopeBlock.peakDbfs() : 0.0;
    const double rms  = haveBlock ? m_bandscopeBlock.rmsDbfs()  : 0.0;
    auto dbfs = [haveBlock](double v) {
        return haveBlock ? QVariant(QString::number(v, 'f', 2)) : QVariant();
    };
    put("adcPeakDbfs", QStringLiteral("ADC peak (uncalibrated pre-DDC dBFS)"),
        dbfs(peak));
    // AC: the deviation about the block's own mean, not about zero, so a
    // converter DC offset is not counted as signal. The row is labelled for it
    // because the two numbers above and below it are absolute and this one is
    // not — a reader comparing adcPeakDbfs with adcRmsDbfs is comparing two
    // different references, and the label is the only place that says so.
    // (#5802.)
    put("adcRmsDbfs", QStringLiteral("ADC RMS, AC (uncalibrated pre-DDC dBFS)"),
        dbfs(rms));
    // The mean the RMS row removed, on the same scale and gate as its
    // neighbours (#5856). Named for where it is measured, not for a cause. A
    // non-zero mean under half a code reports below kEp4FloorDbfs, as
    // adcRmsDbfs does (see Ep4Stats::dcDbfs()).
    put("adcDcDbfs", QStringLiteral("ADC DC level (uncalibrated pre-DDC dBFS)"),
        dbfs(haveBlock ? m_bandscopeBlock.dcDbfs() : 0.0));
    // The same mean, signed, in raw codes: the sign says which rail it sits
    // toward, and it separates a zero mean from a half-code one.
    put("adcDcCodes", QStringLiteral("ADC DC level (signed codes)"),
        haveBlock ? QVariant(QString::number(m_bandscopeBlock.meanCodes(), 'f', 2))
                  : QVariant());
    // Crest factor is scale-free (the calibration offset cancels): ~11-12 dB
    // for a broadband floor over 2048 samples, ~3 dB for a sinusoid. With AC
    // RMS and absolute peak, a large crest can also mean a large DC level;
    // adcDcDbfs above says which (#5856). Not reported when either term is at
    // the floor sentinel (Ep4Stats::crestDb()); the row stays in place.
    const std::optional<double> crest =
        haveBlock ? m_bandscopeBlock.crestDb() : std::nullopt;
    put("adcCrestDb", QStringLiteral("ADC crest factor (dB)"),
        crest ? QVariant(QString::number(*crest, 'f', 2)) : QVariant());
    // Counted with ad9866.v's OWN two thresholds — rxclipp at +2047 and
    // rxclipn at -2048 — and not a symmetric |code| >= 2048, which can
    // never fire on a positive clip because +2048 is not a code a 12-bit
    // two's-complement converter can produce.
    put("adcClippedPerBlock", QStringLiteral("ADC samples at the rail (per 2048)"),
        haveBlock ? QVariant(static_cast<qulonglong>(m_bandscopeBlock.clippedSamples))
                  : QVariant());
    // How old the reading is. A gated sensor's number is a snapshot, and a
    // snapshot with no age on it invites being read as current.
    //
    // GATED ON haveObservation, NOT ON haveBlock, and that is the whole reason
    // the two names exist. This row is what EXPLAINS the six above going
    // absent: an operator who sees six dashes and an age of 46 810 ms knows
    // the gate stopped, where six dashes and a seventh dash says only that
    // something is missing. Expiring the age along with the values would
    // delete the evidence for the expiry.
    put("adcObservedAgoMs", QStringLiteral("ADC level observed (ms ago)"),
        (haveObservation && m_bandscopeBlockClock.isValid())
            ? QVariant(static_cast<qulonglong>(blockAgeMs))
            : QVariant());
    return h;
}


// ─── RFC #4603 PR 3: the client is this radio's memory ───────────────────────

void Hl2Backend::applyRestoredState(const RestoredRadioState& state)
{
    // Validation boundary: the document is operator data from disk. Each field
    // is range-checked once and dropped on failure, never fixed up. Restoring
    // never keys transmit; everything below is a setpoint.
    // Full reset first: applyRestoredState({}) means "no memory for this
    // radio", and RadioModel calls this on every connect so a same-family swap
    // cannot leak radio A's state into radio B.
    m_restoredState = RestoredRadioState{};
    m_haveRestoredState = false;
    m_lnaDbByBand.clear();
    m_driveByBand.clear();
    m_lnaGainDb = gainDefaultDb();
    // The automatic offset is session state and a radio swap ends the session:
    // radio B must not come up attenuated by a decision taken about radio A's
    // antenna. (Hl2GainSplit.h)
    m_lnaAutoOffsetDb = 0;
    // A radio swap ends the session, and an automatic control armed about radio
    // A's antenna has nothing to say about radio B's.
    m_autoRfGainEnabled = false;
    // Nor does a refusal composed about radio A's baseline: the interface
    // promises an empty reason from a backend that has not been asked, and
    // radio B has not been. Left standing, any reader other than the toggle
    // lambda would surface radio A's number as radio B's.
    m_autoRfGainRefusal.clear();
    m_autoGainState = AetherSDR::hl2::AutoGainState{};
    // The same call the constructor makes; a chosen law and floor are read back
    // from rfGain below.
    installDefaultAutoGainLaw();
    m_autoGainLawChosen = false;
    m_autoGainFloorChosen = false;
    m_tuneByBand.clear();
    m_tuneDefaultPercent = -1;
    m_tunePowerPercent = -1;
    m_restoredReceivers.clear();
    m_replayUnreopened.clear();
    m_restoredTxReceiver = 0;
    m_restoredNotches.clear();
    m_autoGainReason = AetherSDR::hl2::AutoGainReason::Disarmed;
    m_autoGainBandKey.clear();
    m_autoGainBaselineDb = 0;
    m_autoGainSampleRateHz = 0;
    m_sinceUnkey.invalidate();
    // The clip totals are a per-session denominator and must not carry radio
    // A's observations into radio B's rate.
    m_adcWindowSamples = 0;
    m_adcOverloadWindowSamples = 0;
    m_adcWindowMs = 0;
    m_adcTotalSamples = 0;
    m_adcTotalOverloadSamples = 0;
    m_adcWindowClock.invalidate();
    m_fwdTotalResponses = 0;
    m_fwdTotalSkipped = 0;
    m_lnaSessionPin = false;
    m_driveDefaultPercent = -1;
    m_rfPowerPercent = 100;       // TransmitModel's session default
    m_sampleRateHz = 48000;       // construction default — radio B must not
                                  // inherit radio A's span (PR #4619 review)
    m_currentBandKey.clear();
    m_currentPowerKey.clear();
    // Same rule for the TX passband: a same-family swap must not carry radio A's
    // eSSB cuts onto radio B. Back to virgin defaults, which for this pair means
    // "the operator has chosen nothing" — so effectiveTxPassband() resumes
    // deriving from the mode until either a restore or the operator says
    // otherwise.
    m_txFilterFromOperator = false;
    m_txFilterLowHz = 300;
    m_txFilterHighHz = 2700;
    // Everything the voice chain OBSERVED goes back to "never reported". These
    // rows answer "what was the chain doing on that over?", and carrying radio
    // A's last ALC figures and held power under radio B's identity is worse
    // than a blank row: it answers a question about this radio with a confident
    // number measured on a different one.
    m_alcGainDb = std::numeric_limits<double>::quiet_NaN();
    m_alcPeakDbfs = std::numeric_limits<double>::quiet_NaN();
    m_fwdPeakWatts = 0.0;
    m_fwdMeterW = 0.0;
    m_fwdPeakHist.clear();
    m_txMicPeakMaxDbfs = -140.0f;
    // The STAGED restore is reset, even though m_micLevel below is not: it
    // names radio A's document and this call may be radio B arriving with no
    // memory. Clearing it is what makes applyRestoredState({}) mean "this radio
    // has nothing stored" for the mic level too.
    m_restoredMicLevel = -1;
    // m_micLevel and m_appliedMicGainLinear are not reset: they mirror the
    // host-side modulator, which a same-family swap does not rebuild. A swap
    // that does rebuild gets a fresh pair via RadioModel::setupBackend().

    RestoredRadioState valid;
    if (restorableRfHz(state.rfFrequencyHz, m_tuningMinHz, m_tuningMaxHz))
        valid.rfFrequencyHz = state.rfFrequencyHz;
    // Accept, then canonicalise to the spelling the menu offers (e.g. NFM ->
    // FM), so the mode combo can find the restored mode. Alias pairs share one
    // WdspChannel mode and the same receive-only status (pinned by
    // hl2_mode_vocabulary_test). Must precede the passband work below, which
    // reads valid.mode.
    if (isKnownModeString(state.mode))
        valid.mode = canonicalOfferedMode(state.mode);
    // A passband is kept only as a sane pair; mode+passband are applied
    // together in pushInitialState() (the #4484 reconciliation).
    if (restorablePassband(state.filterLowHz, state.filterHighHz, /*cw=*/false))
    {
        valid.filterLowHz = state.filterLowHz;
        valid.filterHighHz = state.filterHighHz;
    }
    // Drop pre-#4914 CW passbands. CW filter edges are now carrier-relative
    // ({-250, 250}) rather than audio-relative ({350, 850} at 600 Hz pitch);
    // replaying an old pair adds the BFO twice and silences the marker. Every
    // producer builds a CW passband that contains the carrier, so a pair wholly
    // on one side of zero is an old document. pushInitialState() derives the
    // default and the next capture heals the document.
    if (cwBfoOffsetHz(valid.mode, m_cwPitchHz) != 0.0
        && !(valid.filterLowHz < 0.0 && valid.filterHighHz > 0.0))
    {
        const auto [lo, hi] = defaultPassbandForMode(valid.mode);
        qCInfo(lcHl2) << "HL2: dropping pre-#4914 CW passband"
                      << valid.filterLowHz << ".." << valid.filterHighHz
                      << "for" << valid.mode << "-> mode default" << lo << ".." << hi;
        valid.filterLowHz  = static_cast<double>(lo);
        valid.filterHighHz = static_cast<double>(hi);
    }
    if (state.sampleRateHz > 0)
        valid.sampleRateHz = nearestIqRateHz(state.sampleRateHz);
    // AGC: mode and threshold are validated INDEPENDENTLY, unlike the passband
    // pair. They are two separate controls whose values do not constrain each
    // other — a threshold of 40 means the same thing under "slow" as under
    // "fast" — so a document with one bad field has no reason to lose the good
    // one. The threshold's bound is SliceModel's own 0..100, and a value
    // outside it is DROPPED rather than clamped: clamping would invent a
    // setpoint the operator never chose and then persist it back.
    if (isKnownAgcModeString(state.agcMode))
        valid.agcMode = state.agcMode.trimmed().toLower();
    if (state.agcThreshold >= 0 && state.agcThreshold <= 100)
        valid.agcThreshold = state.agcThreshold;
    // The AGC-off level per receiver. An entry outside 0..100 is dropped, not
    // clamped, like the threshold; entries past the receiver ceiling are ignored.
    for (qsizetype i = 0; i < state.agcOffLevels.size() && i < kMaxReceivers; ++i) {
        const int level = state.agcOffLevels.at(i);
        valid.agcOffLevels.append(level >= 0 && level <= 100 ? level : -1);
    }

    // Per-band maps ride the typed extension's domain sub-objects
    // (RestoredRadioState.h). Values clamp to the hardware's own ranges.
    const QJsonObject rfGain =
        state.extension.value(QStringLiteral("rfGain")).toObject();
    // rfGain.defaultDb is not read (#5829): nothing can set it, so a stored
    // value would freeze first-visit gain forever. Unvisited bands use
    // hl2::kLnaDefaultGainDb. The capture drops the key, and ignoring it is
    // logged with both values so a support log traces back to this.
    if (rfGain.contains(QStringLiteral("defaultDb"))) {
        qCInfo(lcHl2) << "HL2: ignoring stale restored LNA default (#5829)"
                      << rfGain.value(QStringLiteral("defaultDb")).toVariant()
                      << "— unvisited bands come up on"
                      << gainDefaultDb() << "dB";
    }

    // Records the wish only; the connect edge arms it once the restored
    // baseline is applied. Absent means off: default-on for a profile that
    // never expressed a wish is a separate decision (#5535). A stored
    // `autoEnabled: true` arms, including one saved while arming was refused.
    m_autoRfGainWanted =
        rfGain.value(QStringLiteral("autoEnabled")).toBool(false);
    const QJsonObject lnaByBand =
        rfGain.value(QStringLiteral("lnaDbByBand")).toObject();
    for (auto it = lnaByBand.constBegin(); it != lnaByBand.constEnd(); ++it)
        m_lnaDbByBand.insert(it.key(),
                             qBound(gainMinDb(), it.value().toInt(),
                                    gainMaxDb()));
    // The law first: installing one installs its floor, which a chosen floor
    // then overrides. An unknown law or an out-of-range floor is dropped.
    if (const QString law = rfGain.value(QStringLiteral("autoLaw")).toString();
        !law.isEmpty()) {
        if (!setAutoRfGainMode(law)) {
            qCInfo(lcHl2) << "HL2 restore: dropping unknown auto RF gain law" << law;
        }
    }
    if (const QJsonValue floor = rfGain.value(QStringLiteral("autoFloorDb"));
        floor.isDouble()) {
        const int floorDb = floor.toInt(-1);
        if (floorDb >= 0 && floorDb <= kAutoRfGainFloorMaxDb) {
            m_autoGainConfig.maxOffsetDb = floorDb;
            m_autoGainFloorChosen = true;
        } else {
            qCInfo(lcHl2) << "HL2 restore: dropping out-of-range auto RF gain floor"
                          << floor.toVariant();
        }
    }

    const QJsonObject txSetpoints =
        state.extension.value(QStringLiteral("txSetpoints")).toObject();
    if (txSetpoints.contains(QStringLiteral("defaultPercent")))
        m_driveDefaultPercent = qBound(
            0, txSetpoints.value(QStringLiteral("defaultPercent")).toInt(), 100);
    const QJsonObject driveByBand =
        txSetpoints.value(QStringLiteral("driveByBand")).toObject();
    // Build 451: only the mode-group keys; the per-band drives of older builds
    // are dropped (the first save no longer writes them).
    for (auto it = driveByBand.constBegin(); it != driveByBand.constEnd(); ++it)
        if (it.key().startsWith(QLatin1String("mode:")))
            m_driveByBand.insert(it.key(), qBound(0, it.value().toInt(), 100));
    if (txSetpoints.contains(QStringLiteral("tuneDefaultPercent")))
        m_tuneDefaultPercent = qBound(
            0, txSetpoints.value(QStringLiteral("tuneDefaultPercent")).toInt(), 100);
    const QJsonObject tuneByBand =
        txSetpoints.value(QStringLiteral("tuneByBand")).toObject();
    for (auto it = tuneByBand.constBegin(); it != tuneByBand.constEnd(); ++it)
        if (it.key().startsWith(QLatin1String("mode:")))   // build 451
            m_tuneByBand.insert(it.key(), qBound(0, it.value().toInt(), 100));

    // Mic level is dropped, not clamped, when out of range: the floor is mute,
    // so a clamped bad value would silently take the operator off the air.
    // Leaving m_restoredMicLevel at -1 lets setupBackend()'s live slider stand.
    // contains() first: toInt() returns 0 (mute) for a missing key.
    if (txSetpoints.contains(QStringLiteral("micLevel"))) {
        const QJsonValue raw = txSetpoints.value(QStringLiteral("micLevel"));
        const int level = raw.toInt(-1);
        if (raw.isDouble() && level >= 0 && level <= 100) {
            m_restoredMicLevel = migrateRestoredMicLevel(level, txSetpoints);
        } else {
            qCInfo(lcHl2) << "HL2: dropping invalid restored mic level"
                          << raw.toVariant();
        }
    }

    // TX passband: both keys required and validated as a pair, else dropped
    // whole (m_txFilterFromOperator stays false). Bounds match setTxFilter():
    // 12 kHz ceiling from 24 kHz TX audio, edges at least 50 Hz apart.
    if (txSetpoints.contains(QStringLiteral("filterLowHz"))
        && txSetpoints.contains(QStringLiteral("filterHighHz")))
    {
        const int lowHz = txSetpoints.value(QStringLiteral("filterLowHz")).toInt();
        const int highHz = txSetpoints.value(QStringLiteral("filterHighHz")).toInt();
        if (lowHz >= 0 && highHz <= kTxAudioMaxHz && lowHz + 50 <= highHz) {
            m_txFilterLowHz = lowHz;
            m_txFilterHighHz = highHz;
            m_txFilterFromOperator = true;
        } else {
            qCWarning(lcHl2) << "HL2 restore: dropping out-of-range TX passband"
                             << lowHz << ".." << highHz;
        }
    }

    // Every receiver's own state, receiver A first. Entries are validated one
    // by one; a bad entry ends the list there, so the receivers after it do not
    // move up into its slot.
    const QJsonArray receivers =
        state.extension.value(QStringLiteral("receivers")).toArray();
    for (qsizetype i = 0; i < receivers.size() && i < kMaxReceivers; ++i) {
        const std::optional<Receiver> r = receiverFromMemory(receivers.at(i).toObject());
        if (!r) {
            qCInfo(lcHl2) << "HL2 restore: dropping remembered receiver" << i
                          << "and the ones after it";
            break;
        }
        m_restoredReceivers.push_back(*r);
        if (receivers.at(i).toObject().value(QStringLiteral("transmit")).toBool(false))
            m_restoredTxReceiver = static_cast<int>(i);
    }
    // Receiver A's entry, not the flat fields: those follow the transmit
    // receiver, and transmit comes back to its own receiver after the replay.
    if (!m_restoredReceivers.empty()) {
        const Receiver& first = m_restoredReceivers.front();
        valid.rfFrequencyHz = first.sliceFreqHz;
        valid.mode = first.mode;
        valid.filterLowHz = first.filterLowHz;
        valid.filterHighHz = first.filterHighHz;
    }
    const QJsonArray notches =
        state.extension.value(QStringLiteral("notches")).toArray();
    const int maxNotches = capabilities().maxNotchFilters;
    for (const QJsonValue& value : notches) {
        const QJsonObject o = value.toObject();
        NotchRecord notch;
        notch.centerHz = o.value(QStringLiteral("centerHz")).toDouble();
        notch.widthHz = o.value(QStringLiteral("widthHz")).toDouble();
        notch.active = o.value(QStringLiteral("active")).toBool(true);
        if (!restorableRfHz(notch.centerHz, m_tuningMinHz, m_tuningMaxHz)
            || !(notch.widthHz > 0.0 && notch.widthHz <= 12'000.0)) {
            qCInfo(lcHl2) << "HL2 restore: dropping invalid notch" << o;
            continue;
        }
        if (static_cast<int>(m_restoredNotches.size()) >= maxNotches) {
            break;
        }
        m_restoredNotches.push_back(notch);
    }

    m_restoredState = valid;
    m_haveRestoredState = true;
    // Capture-side AGC pair only, reset so a same-family swap cannot write
    // radio A's AGC under radio B. Receivers are not touched: this runs before
    // every connect including reconnects, and live per-receiver AGC must
    // survive a dropped link. Receiver seeding is in connectRadio(), which
    // knows the serial (#4909).
    const Receiver defaults;   // the constructed med/65, named once
    m_agcMode = m_restoredState.agcMode.isEmpty() ? defaults.agcMode
                                                  : m_restoredState.agcMode;
    m_agcThresholdDb = m_restoredState.agcThreshold >= 0
                           ? m_restoredState.agcThreshold
                           : defaults.agcThresholdDb;
    // The remembered AGC-off levels are this radio's document, for the same
    // reason. The open receivers keep theirs until connectRadio() seeds them.
    m_agcOffLevels = m_restoredState.agcOffLevels;
    m_agcOffLevelsLive = false;
    qCInfo(lcHl2) << "HL2 restore: freq" << valid.rfFrequencyHz << "mode"
                  << valid.mode << "filter" << valid.filterLowHz << ".."
                  << valid.filterHighHz << "rate" << valid.sampleRateHz
                  << "agc" << valid.agcMode << valid.agcThreshold
                  << "lna bands" << m_lnaDbByBand.size() << "drive bands"
                  << m_driveByBand.size() << "tune bands" << m_tuneByBand.size()
                  << "receivers" << m_restoredReceivers.size()
                  << "notches" << m_restoredNotches.size();
}

// Seeds every receiver's AGC pair (unlike mode/passband, which are per-slice):
// AGC is captured as one flat setting. With no memory the defaults are written
// rather than skipped, since buildReceivers() carries state across rebuilds.
// Called only from connectRadio() when the radio identity changed or receivers
// were rebuilt, never on a reconnect. Mode and threshold apply independently.
// Seeds the struct only; beginDspSetup()/pushInitialState() push it to the DSP.
void Hl2Backend::seedReceiverAgc()
{
    ananUnkeyEvent(QStringLiteral("seedReceiverAgc"));
    const Receiver defaults;   // the constructed med/65, named once
    const bool haveMode =
        m_haveRestoredState && !m_restoredState.agcMode.isEmpty();
    const bool haveThreshold =
        m_haveRestoredState && m_restoredState.agcThreshold >= 0;
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        Receiver& r = m_rx[i];
        // The AGC-off level is per receiver: the remembered one for this
        // index, else the default. Pushed to the DSP with the AGC pair.
        const int offLevel = rememberedAgcOffLevel(static_cast<int>(i));
        r.agcOffLevel = offLevel >= 0 ? offLevel : defaults.agcOffLevel;
        r.agcMode = haveMode ? m_restoredState.agcMode : defaults.agcMode;
        r.agcThresholdDb = haveThreshold ? m_restoredState.agcThreshold
                                         : defaults.agcThresholdDb;
        r.agcModeBeforeDigital.clear();
        // A receiver already in DIGU/DIGL runs AGC off over the seeded mode.
        followModeAgc(r, QString(), digiAgcMode());
    }
    // Prime the remembered pair from what was just seeded, so a capture taken
    // before the operator touches the control records the restored value rather
    // than falling back through an empty member. The seeded mode, not a data
    // mode's off.
    if (!m_rx.empty()) {
        const Receiver& first = m_rx.front();
        m_agcMode = first.agcModeBeforeDigital.isEmpty()
                        ? first.agcMode : first.agcModeBeforeDigital;
        m_agcThresholdDb = first.agcThresholdDb;
    }
    m_agcOffLevelsLive = true;
}

QJsonObject Hl2Backend::receiverMemoryJson(const Receiver& r)
{
    // No AGC here: it is captured flat (seedReceiverAgc), not per receiver.
    return QJsonObject{
        {QStringLiteral("freqHz"), r.sliceFreqHz},
        {QStringLiteral("ncoHz"), r.ncoHz},
        {QStringLiteral("mode"), r.mode},
        {QStringLiteral("filterLowHz"), r.filterLowHz},
        {QStringLiteral("filterHighHz"), r.filterHighHz},
        {QStringLiteral("nbKind"), static_cast<int>(r.nbKind)},
        {QStringLiteral("nbLevel"), r.nbLevel},
        {QStringLiteral("nbFill"), static_cast<int>(r.nbFill)},
        {QStringLiteral("apfOn"), r.apfOn},
        {QStringLiteral("apfLevel"), r.apfLevel},
        {QStringLiteral("anfOn"), r.anfOn},
        {QStringLiteral("anfLevel"), r.anfLevel},
        {QStringLiteral("squelchOn"), r.squelchOn},
        {QStringLiteral("squelchLevel"), r.squelchLevel},
        {QStringLiteral("ritOn"), r.ritOn},
        {QStringLiteral("ritHz"), r.ritHz},
        {QStringLiteral("xitOn"), r.xitOn},
        {QStringLiteral("xitHz"), r.xitHz},
        {QStringLiteral("audioGain"), qRound(r.audioGain * 100.0f)},
        {QStringLiteral("audioPan"), r.audioPanPercent},
    };
}

std::optional<Hl2Backend::Receiver> Hl2Backend::receiverFromMemory(const QJsonObject& o) const
{
    // Operator data from disk: each field is checked and a bad one is dropped
    // to the default, never clamped into a value nobody chose.
    const double freqHz = o.value(QStringLiteral("freqHz")).toDouble();
    const QString mode = o.value(QStringLiteral("mode")).toString();
    if (!restorableRfHz(freqHz, m_tuningMinHz, m_tuningMaxHz) || !isKnownModeString(mode)) {
        return std::nullopt;
    }
    Receiver r;
    r.sliceFreqHz = freqHz;
    r.ncoHz = freqHz;
    r.mode = canonicalOfferedMode(mode);
    const auto [defaultLo, defaultHi] = defaultPassbandForMode(r.mode);
    r.filterLowHz = defaultLo;
    r.filterHighHz = defaultHi;
    const int lo = o.value(QStringLiteral("filterLowHz")).toInt(defaultLo);
    const int hi = o.value(QStringLiteral("filterHighHz")).toInt(defaultHi);
    if (restorablePassband(lo, hi, cwBfoOffsetHz(r.mode, m_cwPitchHz) != 0.0)) {
        r.filterLowHz = lo;
        r.filterHighHz = hi;
    }
    const double ncoHz = o.value(QStringLiteral("ncoHz")).toDouble();
    if (restorableRfHz(ncoHz, m_tuningMinHz, m_tuningMaxHz)) {
        r.ncoHz = ncoHz;
    }
    auto percent = [&o](const char* key, int fallback) {
        const int v = o.value(QLatin1String(key)).toInt(-1);
        return (v >= 0 && v <= 100) ? v : fallback;
    };
    auto flag = [&o](const char* key, bool fallback) {
        const QJsonValue v = o.value(QLatin1String(key));
        return v.isBool() ? v.toBool() : fallback;
    };
    auto offset = [&o](const char* key) {
        const int v = o.value(QLatin1String(key)).toInt(0);
        return std::abs(v) <= kRitXitMaxHz ? v : 0;
    };
    if (const int kind = o.value(QStringLiteral("nbKind")).toInt(-1);
        isValidNoiseBlankerKind(kind)) {
        r.nbKind = static_cast<NoiseBlankerKind>(kind);
    }
    if (const int fill = o.value(QStringLiteral("nbFill")).toInt(-1);
        isValidNoiseBlankerFill(fill)) {
        r.nbFill = static_cast<NoiseBlankerFill>(fill);
    }
    r.nbLevel = percent("nbLevel", r.nbLevel);
    r.apfOn = flag("apfOn", r.apfOn);
    r.apfLevel = percent("apfLevel", r.apfLevel);
    r.anfOn = flag("anfOn", r.anfOn);
    r.anfLevel = percent("anfLevel", r.anfLevel);
    r.squelchOn = flag("squelchOn", r.squelchOn);
    r.squelchLevel = percent("squelchLevel", r.squelchLevel);
    r.ritOn = flag("ritOn", false);
    r.ritHz = offset("ritHz");
    r.xitOn = flag("xitOn", false);
    r.xitHz = offset("xitHz");
    // Build 268 (operator, 11.11: "the user is deafened at start"): a receiver
    // with no saved level starts at 1 %, as every volume control does.
    r.audioGain = static_cast<float>(percent("audioGain", 1)) / 100.0f;
    r.audioPanPercent = percent("audioPan", r.audioPanPercent);
    r.nbEchoPending = true;
    return r;
}

void Hl2Backend::seedOpenReceiversFromMemory()
{
    const std::size_t count = std::min(m_rx.size(), m_restoredReceivers.size());
    for (std::size_t i = 0; i < count; ++i) {
        Receiver& r = m_rx[i];
        const Receiver& memory = m_restoredReceivers[i];
        // Receiver A's frequency, mode and passband came in through the flat
        // fields, taken from this same entry; the others take their own.
        if (i > 0) {
            const QString previousMode = r.mode;
            r.sliceFreqHz = memory.sliceFreqHz;
            r.mode = memory.mode;
            r.filterLowHz = memory.filterLowHz;
            r.filterHighHz = memory.filterHighHz;
            followModeAgc(r, previousMode, digiAgcMode());
        }
        seedReceiverExtras(r, memory);
    }
}

void Hl2Backend::seedReceiverExtras(Receiver& r, const Receiver& memory) const
{
    r.nbKind = memory.nbKind;
    r.nbLevel = memory.nbLevel;
    r.nbFill = memory.nbFill;
    r.apfOn = memory.apfOn;
    r.apfLevel = memory.apfLevel;
    r.anfOn = memory.anfOn;
    r.anfLevel = memory.anfLevel;
    r.squelchOn = memory.squelchOn;
    r.squelchLevel = memory.squelchLevel;
    r.ritOn = memory.ritOn;
    r.ritHz = memory.ritHz;
    r.xitOn = memory.xitOn;
    r.xitHz = memory.xitHz;
    r.audioGain = memory.audioGain;
    r.audioPanPercent = memory.audioPanPercent;
    r.nbEchoPending = true;
    // The pan centre only where the receiver still listens inside it.
    const double usableHz = m_sampleRateHz / 2.0 * kUsablePassbandFraction;
    if (std::abs(rxTunedHz(r) - memory.ncoHz) <= usableHz) {
        r.ncoHz = memory.ncoHz;
    } else {
        r.ncoHz = rxTunedHz(r);
    }
}

void Hl2Backend::replayRestoredSession()
{
    if (!m_sessionReplayPending) {
        return;
    }
    m_sessionReplayPending = false;
    // Notches first: a receiver added below is seeded with them when it opens.
    // createNotch() mints the ids and reports each one, which is what puts the
    // markers back on the panadapter.
    for (const NotchRecord& notch : m_restoredNotches) {
        const int before = m_nextNotchId;
        createNotch(notch.centerHz, notch.widthHz);
        if (!notch.active && m_nextNotchId != before) {
            AetherSDR::NotchDelta delta;
            delta.active = false;
            setNotch(before, delta);
        }
    }
    // Receivers B..: each through the same add the operator uses, so the
    // receiver ceiling at this span still decides how many come back.
    // From the count already running: an explicit numRx connect param may have
    // opened more than receiver A, and those take their slots in the list.
    const double usableHz = m_sampleRateHz / 2.0 * kUsablePassbandFraction;
    m_replayUnreopened.clear();
    for (std::size_t i = m_rx.size(); i < m_restoredReceivers.size(); ++i) {
        Receiver seed = m_restoredReceivers[i];
        if (std::abs(rxTunedHz(seed) - seed.ncoHz) > usableHz) {
            seed.ncoHz = rxTunedHz(seed);
        }
        if (!addReceiver(seed)) {
            // Kept, not dropped: the capture this replay triggers would
            // otherwise erase them, and a later connect may have room.
            m_replayUnreopened.assign(m_restoredReceivers.begin()
                                          + static_cast<std::ptrdiff_t>(i),
                                      m_restoredReceivers.end());
            qCInfo(lcHl2) << "HL2 restore:" << m_replayUnreopened.size()
                          << "remembered receiver(s) not reopened; kept for the next connect";
            break;
        }
    }
    // Transmit back on the receiver that held it. Ownership only, never a key;
    // setTxSlice() moves the TX NCO and the band memory with it.
    if (m_restoredTxReceiver > 0) {
        if (const auto* ids = m_ids.byDdc(m_restoredTxReceiver))
            setTxSlice(ids->uiNumber);
    }
}

RestoredRadioState Hl2Backend::currentOperatingState() const
{
    RestoredRadioState state;
    if (const Receiver* txRx = rx(m_txDdc)) {
        state.rfFrequencyHz = txRx->sliceFreqHz;
        state.mode = txRx->mode;
        state.filterLowHz = txRx->filterLowHz;
        state.filterHighHz = txRx->filterHighHz;
    }
    // The AGC pair, from the LAST RECEIVER THE OPERATOR TOUCHED rather than
    // from the transmit one — see setSliceAgc(). FLAT, not per-band: unlike
    // drive and LNA — where the right value is a property of the band — an
    // operator's AGC is a property of how they like to listen, and making it
    // jump on a band change would be the same surprise the TX passband comment
    // above rejects. Falls back to the transmit receiver before the operator
    // has set anything this session, so a capture taken on a fresh connect
    // still records a real value rather than a default.
    if (!m_agcMode.isEmpty()) {
        state.agcMode = m_agcMode;
        state.agcThreshold = m_agcThresholdDb;
    } else if (const Receiver* txRx = rx(m_txDdc)) {
        state.agcMode = txRx->agcModeBeforeDigital.isEmpty()
                            ? txRx->agcMode : txRx->agcModeBeforeDigital;
        state.agcThreshold = txRx->agcThresholdDb;
    }
    // The AGC-off level per receiver: the remembered list, with the open
    // receivers' current levels over it once they hold this radio's values.
    state.agcOffLevels = m_agcOffLevels;
    if (m_agcOffLevelsLive) {
        for (std::size_t i = 0; i < m_rx.size(); ++i) {
            while (state.agcOffLevels.size() <= static_cast<qsizetype>(i))
                state.agcOffLevels.append(-1);
            state.agcOffLevels[static_cast<qsizetype>(i)] = m_rx[i].agcOffLevel;
        }
    }
    state.sampleRateHz = m_sampleRateHz;

    // The maps plus the live values under the current band key — so a capture
    // between band changes still records the operator's latest tweaks.
    QJsonObject lnaByBand;
    for (auto it = m_lnaDbByBand.constBegin(); it != m_lnaDbByBand.constEnd(); ++it)
        lnaByBand.insert(it.key(), it.value());
    QJsonObject driveByBand;
    for (auto it = m_driveByBand.constBegin(); it != m_driveByBand.constEnd(); ++it)
        driveByBand.insert(it.key(), it.value());
    if (!m_currentBandKey.isEmpty()) {
        // Same preservation rule as rememberCurrentBandState(): this capture
        // runs on any debounced store, so it must not persist the session pin
        // either (#5402).
        lnaByBand.insert(
            m_currentBandKey,
            AetherSDR::hl2::bandMemoryWriteback(
                m_lnaGainDb, m_lnaSessionPin,
                m_lnaDbByBand.contains(m_currentBandKey),
                m_lnaDbByBand.value(m_currentBandKey)));
    }
    if (!m_currentPowerKey.isEmpty())   // build 451: drive is per mode group
        driveByBand.insert(m_currentPowerKey, m_rfPowerPercent);

    // The auto-gain switch is persisted here, not in AppSettings (docs/HERMES.md:
    // values the radio cannot store go in OperatingState). Only the switch: the
    // loop's offset is transient (see m_lnaAutoOffsetDb). No "defaultDb" key
    // (#5829); see applyRestoredState().
    QJsonObject rfGain{{QStringLiteral("lnaDbByBand"), lnaByBand},
                       // The wish (m_autoRfGainWanted), not the running flag:
                       // they differ when arming was declined, and persisting
                       // false then would stop it ever arming again.
                       {QStringLiteral("autoEnabled"), m_autoRfGainWanted}};
    if (m_autoGainLawChosen) {
        rfGain.insert(QStringLiteral("autoLaw"), m_autoGainMode);
    }
    if (m_autoGainFloorChosen) {
        rfGain.insert(QStringLiteral("autoFloorDb"), m_autoGainConfig.maxOffsetDb);
    }
    QJsonObject txSetpoints{{QStringLiteral("driveByBand"), driveByBand}};
    if (m_driveDefaultPercent >= 0)
        txSetpoints.insert(QStringLiteral("defaultPercent"), m_driveDefaultPercent);
    QJsonObject tuneByBand;
    for (auto it = m_tuneByBand.constBegin(); it != m_tuneByBand.constEnd(); ++it)
        tuneByBand.insert(it.key(), it.value());
    if (!tuneByBand.isEmpty())
        txSetpoints.insert(QStringLiteral("tuneByBand"), tuneByBand);
    if (m_tuneDefaultPercent >= 0)
        txSetpoints.insert(QStringLiteral("tuneDefaultPercent"), m_tuneDefaultPercent);

    // The TX passband is flat, not per band or mode: it is one pair of
    // sliders, and per-band memory would move them on their own. Written only
    // once the operator has chosen; persisting the mode default would look like
    // an override and suppress the per-mode derivation.
    if (m_txFilterFromOperator) {
        txSetpoints.insert(QStringLiteral("filterLowHz"), m_txFilterLowHz);
        txSetpoints.insert(QStringLiteral("filterHighHz"), m_txFilterHighHz);
    }

    // Mic level, flat: it depends on voice and mic, not band. The HL2 has no
    // mic-gain register, so the client is the only memory. Radios that store
    // it themselves don't declare ClientSettingsDomain::TxSetpoints, so this
    // extension field never reaches them. Unconditional: 0 (mute) must
    // round-trip; see the -1 sentinel on m_restoredMicLevel.
    txSetpoints.insert(QStringLiteral("micLevel"), m_micLevel);
    // The curve that level is a position ON, so a document written by one build
    // is not silently re-interpreted by another. Absent means curve 1, the
    // +20 dB upper leg this radio shipped with before the ALC's makeup gain was
    // removed; see migrateRestoredMicLevel(). Written unconditionally beside the
    // level, because a level without its curve is the ambiguity this key exists
    // to end — and written as a NUMBER rather than a build string, so the next
    // change to the mapping is a comparison rather than a table of versions.
    txSetpoints.insert(QStringLiteral("micLevelCurve"), kMicLevelCurve);
    // Receivers in DDC order, so A is first and a closed one leaves no gap.
    QJsonArray receivers;
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        QJsonObject entry = receiverMemoryJson(m_rx[i]);
        if (static_cast<int>(i) == m_txDdc)
            entry.insert(QStringLiteral("transmit"), true);
        receivers.append(entry);
    }
    for (const Receiver& r : m_replayUnreopened)
        receivers.append(receiverMemoryJson(r));
    // Until the replay has run, the remembered notches are still the truth;
    // store() rebuilds the document, so leaving them out would erase them.
    QJsonArray notches;
    for (const NotchRecord& notch : m_sessionReplayPending ? m_restoredNotches : m_notches) {
        notches.append(QJsonObject{{QStringLiteral("centerHz"), notch.centerHz},
                                   {QStringLiteral("widthHz"), notch.widthHz},
                                   {QStringLiteral("active"), notch.active}});
    }
    // Same for the receivers while none are running or B.. are not yet back.
    if (m_rx.empty() || m_sessionReplayPending) {
        receivers = QJsonArray{};
        for (std::size_t i = 0; i < m_restoredReceivers.size(); ++i) {
            QJsonObject entry = receiverMemoryJson(m_restoredReceivers[i]);
            if (static_cast<int>(i) == m_restoredTxReceiver)
                entry.insert(QStringLiteral("transmit"), true);
            receivers.append(entry);
        }
    }
    state.extension = QJsonObject{{QStringLiteral("rfGain"), rfGain},
                                  {QStringLiteral("txSetpoints"), txSetpoints},
                                  {QStringLiteral("receivers"), receivers},
                                  {QStringLiteral("notches"), notches}};
    state.extensionSchemaVersion = 1;
    return state;
}

// The one true LNA BASELINE application: it sets the operator's number and
// re-derives what the wire carries. Shared by the operator path (setPanRfGain)
// and the band-memory path so the two can't drift (PR #4619 review).
//
// This is deliberately the ONLY writer of m_lnaGainDb outside the connect seed,
// and it is deliberately not what an automatic control calls — see
// setLnaAutoOffsetDb() and Hl2GainSplit.h for why an automatic writer on this
// path destroys the per-band memory and the persisted operating state.
void Hl2Backend::applyLnaGainDb(int gainDb)
{
    ananUnkeyEvent(QStringLiteral("applyLnaGainDb %1").arg(gainDb));
    m_lnaGainDb = gainDb;
    pushEffectiveLnaGain();
}

int Hl2Backend::lnaEffectiveDb() const noexcept
{
    return AetherSDR::hl2::effectiveLnaGain(m_lnaGainDb, m_lnaAutoOffsetDb,
                                            gainMinDb(), gainMaxDb())
        .effectiveDb;
}

// The automatic attenuation below the operator's baseline. NON-NEGATIVE by
// construction: this axis has no representation for a gain above the number the
// operator set, so no automatic control built on it can make the radio louder
// than they asked (Hl2GainSplit.h).
//
// It does NOT touch m_lnaGainDb, m_lnaDbByBand, m_lnaSessionPin or
// notifyOperatingStateChanged(). That is the whole point: nothing here is the
// operator's intent, so nothing here may be persisted as if it were.
void Hl2Backend::setLnaAutoOffsetDb(int offsetDb)
{
    const int requested = offsetDb < 0 ? 0 : offsetDb;
    if (requested == m_lnaAutoOffsetDb)
        return;
    m_lnaAutoOffsetDb = requested;
    pushEffectiveLnaGain();
}

// Register write, dB-reference lockstep and every-pan echo all use the
// effective value, not the baseline: spectrum and S-meter render through
// m_dbRef, so the reference must move with every gain change, manual or
// automatic, or the trace slides.
// Arm or disarm the automatic control. Radio-wide: there is one AD9866.
void Hl2Backend::setAutoRfGain(bool on)
{
    // A declined arm is a third state (wanted true, enabled false), so the
    // guard checks both flags; an "off" from there must reach the disarm
    // branch, the only writer of wanted = false (#5828). Every disarm side
    // effect is inert from the refused state. on/enabled/!wanted is
    // unreachable: enabled = true is always followed by wanted = true.
    if (on == m_autoRfGainEnabled && on == m_autoRfGainWanted) {
        return;
    }
    if (on) {
        // REFUSED, NOT CLAMPED. See kAutoRfGainMaxBaselineDb. Moving the
        // operator's own number so the feature could be switched on would be a
        // UI reporting one value while the wire carried another.
        // Defensive: every writer of m_lnaGainDb clamps to the native range,
        // so no baseline above the ceiling exists today.
        if (m_lnaGainDb > kAutoRfGainMaxBaselineDb) {
            // The request survives the refusal and is persisted, so the next
            // connect from a trusted baseline arms without asking twice.
            m_autoRfGainWanted = true;
            // Kept for the GUI (#5817): shown on the panadapter and read by
            // screen readers, so translated and without an issue number.
            m_autoRfGainRefusal = tr(
                       "Auto RF gain declined — the RF Gain baseline is "
                       "%1 dB, above this radio's %2 dB maximum. Lower RF "
                       "Gain to %2 dB or below and try again. "
                       "Your setting has not been changed.")
                       .arg(m_lnaGainDb)
                       .arg(kAutoRfGainMaxBaselineDb);
            qWarning().noquote()
                << QStringLiteral("Hl2Backend: ") + m_autoRfGainRefusal;
            // SETTLED AS NOT ARMED, and said so. A refusal that only the
            // caller's own readback could discover was invisible on the two
            // routes that have no readback: the restore below and the bridge.
            emit autoRfGainArmSettled(false);
            // The surviving wish is persisted state, so republish. After
            // autoRfGainArmSettled to match the other branches. This writes on
            // every declined ask, bounded today by connects, clicks and bridge
            // verbs and debounced by scheduleOperatingStateSave(); a periodic
            // re-arm would need its own guard.
            notifyOperatingStateChanged();
            return;
        }
        // CLEARED ON SUCCESS. A reason that outlived the refusal it describes
        // would be shown against a later, unrelated failure.
        m_autoRfGainRefusal.clear();
        m_autoGainState = AetherSDR::hl2::AutoGainState{};
        m_autoGainBandKey = m_currentBandKey;
        m_autoGainBaselineDb = m_lnaGainDb;
        m_autoGainSampleRateHz = m_sampleRateHz;
        m_autoGainReason = AetherSDR::hl2::AutoGainReason::Warmup;
        // Not keyed since arming. A stale unkey stamp from earlier in the
        // session would hold the loop off for no reason, or -- worse -- fail to.
        m_sinceUnkey.invalidate();
        m_autoRfGainEnabled = true;
        m_autoRfGainWanted = true;
        // A law that releases on a measurement needs the stream that carries
        // it. Ordered AFTER m_autoRfGainEnabled, which is what it reads.
        applyBandscopeForAutoGain();
        qCInfo(lcHl2) << "HL2 auto RF gain: ARMED at baseline" << m_lnaGainDb
                      << "dB, floor" << m_autoGainConfig.maxOffsetDb << "dB below";
        emit autoRfGainArmSettled(true);
    } else {
        // WAS IT ACTUALLY RUNNING. Read before the flag is cleared, and used
        // only for the log: the two states that reach here with it false are a
        // decline still standing, and the window inside a connect after
        // applyRestoredState() has restored autoEnabled:true and before the
        // linkUp handler has tried to arm on it. Neither has a baseline to
        // restore, and the old sentence claimed one for both.
        const bool wasRunning = m_autoRfGainEnabled;
        m_autoRfGainEnabled = false;
        // The operator turning it OFF is a preference, and is persisted as one.
        // A REFUSAL ITSELF still does not reach here -- the arm branch returns
        // before this -- so a radio that declined to arm keeps the operator's
        // "on" recorded and arms on the next connect that allows it. What DOES
        // reach here is the operator's later, explicit withdrawal of that "on",
        // which is a different event and is what #5828 was about.
        m_autoRfGainWanted = false;
        // Cleared here because an off that took is a successful attempt, and
        // IAutoRfGainControl defines lastArmRefusalReason() as empty after one;
        // the bridge reply and MainWindow's accessible description both read it.
        // Must precede the emit: onAutoRfGainArmSettled reads it on entry.
        m_autoRfGainRefusal.clear();
        applyBandscopeForAutoGain();
        m_autoGainReason = AetherSDR::hl2::AutoGainReason::Disarmed;
        m_autoGainState = AetherSDR::hl2::AutoGainState{};
        // ONE ACTION, from any state. A switch that left the radio attenuated
        // after being turned off would be a control that does not undo itself.
        setLnaAutoOffsetDb(0);
        if (wasRunning) {
            qCInfo(lcHl2) << "HL2 auto RF gain: disarmed, baseline" << m_lnaGainDb
                          << "dB restored";
        } else {
            qCInfo(lcHl2) << "HL2 auto RF gain: request withdrawn; the loop was "
                             "not running, so there is no baseline to restore";
        }
        emit autoRfGainArmSettled(false);
    }
    // BOTH BRANCHES ABOVE MOVED m_autoRfGainWanted, which currentOperatingState()
    // publishes. Reached only past the opening guard, so an idempotent call -- the
    // operator re-asserting a switch that is already where they want it -- still
    // announces nothing.
    notifyOperatingStateChanged();
}

// The operator's floor. Applied live: pulling it in while the loop is holding
// more than the new floor makes the policy surrender the excess on its next
// evaluation, in one step rather than at the release rate, because that is a
// bound being enforced rather than the loop deciding to release.
void Hl2Backend::setAutoRfGainFloorDb(int floorDb)
{
    const int clamped = floorDb < 0 ? 0
                      : (floorDb > kAutoRfGainFloorMaxDb ? kAutoRfGainFloorMaxDb
                                                         : floorDb);
    if (clamped == m_autoGainConfig.maxOffsetDb) {
        return;
    }
    m_autoGainConfig.maxOffsetDb = clamped;
    m_autoGainFloorChosen = true;
    qCInfo(lcHl2) << "HL2 auto RF gain: floor set to" << clamped
                  << "dB below the operator's baseline";
    notifyOperatingStateChanged();
}

// The law a backend starts with, and the only place that says so: the
// constructor, applyRestoredState() and the name "default" all come here. Not a
// constant: the bias budget is computed from the gate period MetisClient
// actually runs, never from a literal, so the two cannot drift apart.
Hl2Backend::AutoGainLaw Hl2Backend::defaultAutoGainLaw()
{
    using namespace AetherSDR::hl2;
    return {QStringLiteral("bandscope"),
            bandscopeReleaseConfig(
                gatedPeakBiasDbForPeriod(MetisClient::bandscopeSamplePeriodMs()))};
}

// The name and the numbers together, so that no caller can install one without
// the other. Touches nothing else: no state, no gate. The constructor runs it
// before m_metis exists.
void Hl2Backend::installDefaultAutoGainLaw()
{
    // ANAN-100D port: the default law releases on HL2 bandscope headroom,
    // which ANAN does not have; "ramp" acts on the ADC overload bit alone.
    const AutoGainLaw law{QStringLiteral("ramp"), AetherSDR::hl2::AutoGainConfig{}};
    m_autoGainConfig = law.config;
    m_autoGainMode = law.name;
}

// Which of Hl2AutoGainPolicy.h's configurations the loop runs. Applied live:
// the state is NOT reset, because the offset the radio is actually holding is
// real whichever law asked for it, and the policy's own ceiling check gives
// back any excess on its next evaluation, in one step.
bool Hl2Backend::setAutoRfGainMode(const QString& mode)
{
    using namespace AetherSDR::hl2;
    const QString m = mode.trimmed().toLower();
    AutoGainLaw law;
    if (m == QLatin1String("bandscope") || m == QLatin1String("default")) {
        // The one law here whose release rests on a measurement. "default" is
        // whatever defaultAutoGainLaw() returns, not a second name for one law.
        law = defaultAutoGainLaw();
    } else if (m == QLatin1String("ramp")) {
        law = {QStringLiteral("ramp"), AutoGainConfig{}};
    } else if (m == QLatin1String("probe") || m == QLatin1String("probing")) {
        law = {QStringLiteral("probe"), probingReleaseConfig()};
    } else if (m == QLatin1String("binary")) {
        law = {QStringLiteral("binary"), binaryHighLowConfig()};
    } else {
        qWarning().noquote()
            << QStringLiteral("Hl2Backend: auto RF gain mode \"%1\" is not one of "
                              "bandscope|ramp|probe|binary. The law has not been "
                              "changed.")
                   .arg(mode);
        return false;
    }
    m_autoGainConfig = law.config;
    m_autoGainMode = law.name;
    // The law installs its own floor, so an earlier floor choice is gone with it.
    m_autoGainLawChosen = (m != QLatin1String("default"));
    m_autoGainFloorChosen = false;
    notifyOperatingStateChanged();
    // A law that needs the wideband reading needs the stream that carries it.
    // Called unconditionally so that switching AWAY from bandscope mode also
    // releases the gate, rather than leaving it running for a law that ignores
    // it.
    applyBandscopeForAutoGain();
    qCInfo(lcHl2) << "HL2 auto RF gain: law set to" << m_autoGainMode
                  << "- step" << m_autoGainConfig.attackStepDb
                  << "dB, floor" << m_autoGainConfig.maxOffsetDb
                  << "dB, probe confirm" << m_autoGainConfig.probeConfirmMs << "ms"
                  << ", headroom required" << m_autoGainConfig.requireHeadroomToRelease;
    return true;
}

// Arms the bandscope gate that a law with requireHeadroomToRelease needs
// (without it the offset never releases and reports HeadroomAbsent).
// Only releases a gate this function started (m_bandscopeOwnedByAutoGain), so
// an operator's manual `bandscope.enable` is never stomped.
void Hl2Backend::applyBandscopeForAutoGain()
{
    const bool wanted = m_connected && m_autoRfGainEnabled
                     && m_autoGainConfig.requireHeadroomToRelease;
    // m_bandscopeEnabled IS READ HERE AND NEVER WRITTEN. Since #5650 it mirrors
    // LinkCounters::bandscopeEnabled — the gate as MetisClient actually has it,
    // not the request this backend made. That makes it the honest answer to
    // "is it already running", which is the only question asked of it below;
    // writing it would put a request where the health row expects an
    // observation, which is exactly what #5650's review removed.
    if (wanted) {
        if (m_bandscopeEnabled) {
            // Already running. If the operator started it, it stays theirs and
            // the loop simply reads what is there; claiming it here would mean
            // disarming the loop later switched off a stream we never started.
            return;
        }
        m_bandscopeOwnedByAutoGain = true;
    } else {
        if (!m_bandscopeOwnedByAutoGain) {
            return;             // never ours, so never ours to release
        }
        m_bandscopeOwnedByAutoGain = false;
    }
    if (m_metis) {
        QMetaObject::invokeMethod(m_metis, "setBandscopeEnabled",
                                  Qt::QueuedConnection,
                                  Q_ARG(bool, wanted));
    }
    qCInfo(lcHl2) << "HL2 auto RF gain: wideband bandscope"
                  << (wanted ? "enabled" : "released")
                  << "for the measured release";
}

// One evaluation of the control law, on the telemetry publish that carried the
// observation. Every decision is in Hl2AutoGainPolicy.h; this function only
// gathers the inputs, applies the instruction, and owns the clocks.
int Hl2Backend::ananRxAtt(int rx) const
{
    if (rx < 0 || rx > 1)
        return 0;
    if (m_ananCapture.running && m_ananCapture.wanted[rx])
        return ananAttMax();   // own-noise capture (Setup > Receive)
    if (m_ananAutoOn[rx])
        return m_ananAutoAtt[rx];
    return rx == 0 ? std::clamp(-m_lnaGainDb, 0, ananAttMax())
                   : m_ananRx2ManualAtt;
}

bool Hl2Backend::ananOwnsAtt(int rx) const
{
    return rx == 0 || (rx == 1 && m_ananAdc[1] != m_ananAdc[0]);
}

void Hl2Backend::ananPushAttenuators()
{
    // Attenuator per ADC: RX1's on its ADC; RX2's on the other ADC when it
    // listens there; an ADC nobody listens to gets 0 dB.
    int adcAtt[2] = {0, 0};
    adcAtt[m_ananAdc[0]] = ananRxAtt(0);
    if (m_rx.size() >= 2 && ananOwnsAtt(1))
        adcAtt[m_ananAdc[1]] = ananRxAtt(1);
    for (int adc = 0; adc < 2; ++adc) {
        if (adcAtt[adc] == m_ananAdcAttPushed[adc] || !m_metis)
            continue;
        ananUnkeyEvent(QStringLiteral("ADC%1 att %2 -> %3 dB").arg(adc + 1)
                           .arg(m_ananAdcAttPushed[adc]).arg(adcAtt[adc]));
        m_ananAdcAttPushed[adc] = adcAtt[adc];
        QMetaObject::invokeMethod(m_metis, "setAdcAttenuation", Qt::QueuedConnection,
                                  Q_ARG(int, adc), Q_ARG(int, adcAtt[adc]));
    }
    // Each pan shows the attenuator of ITS receiver's ADC.
    for (const auto& ids : m_ids.all()) {
        const int rx = ids.ddcIndex;
        const int shown = (rx == 1 && !ananOwnsAtt(1)) ? ananRxAtt(0) : ananRxAtt(rx);
        if (m_ananPanEcho.value(ids.panId, 999) == shown)
            continue;
        m_ananPanEcho.insert(ids.panId, shown);
        emit panRfGainChanged(ids.panId, -shown);
    }
}

// ANAN fork build 960 (operator, 03.12: "users complain that the applet's
// equaliser does not work on transmit -- changes are not taken until it goes
// back to receive; it must act at once"). OUR ERROR, of build 717: the
// transmit side was sent from ananNoiseLineStep(), which runs on the
// receiver's spectrum frames -- and there are none to the noise line while
// transmitting, so a change waited for receive. Now also from
// ananSyncUiState() on the 300 ms UI timer, which runs on transmit as well;
// the version check sends each change once.
void Hl2Backend::ananPushTxGraphicEq()
{
    if (!m_txDsp)
        return;
    const auto& ui = anan::AnanUiState::instance();
    if (m_txDsp == m_txGeqDsp && ui.graphicEqVersion == m_txGeqVersion)
        return;
    m_txGeqDsp = m_txDsp;
    m_txGeqVersion = ui.graphicEqVersion;
    Hl2TxDsp* tx = m_txDsp;
    const bool on = ui.graphicEqOn[1];
    const std::array<double, 8> db = ui.graphicEqDb[1];
    QMetaObject::invokeMethod(tx, [tx, on, db] { tx->setGraphicEq(on, db); },
                              Qt::QueuedConnection);
}

void Hl2Backend::ananSyncUiState()
{
    ananPushTxGraphicEq();   // build 960: on transmit too
    auto& ui = anan::AnanUiState::instance();
    ui.panRx.clear();
    ui.panOwnsAtt.clear();
    for (const auto& ids : m_ids.all()) {
        ui.panRx.insert(ids.panId, ids.ddcIndex);
        ui.panOwnsAtt.insert(ids.panId, ananOwnsAtt(ids.ddcIndex));
    }
    for (int rx = 0; rx < 2; ++rx) {
        const bool on = ui.autoWanted[rx] && ananOwnsAtt(rx)
                        && static_cast<int>(m_rx.size()) > rx;
        if (on == m_ananAutoOn[rx])
            continue;
        if (on) {
            // Start from the attenuation the receiver had by hand.
            m_ananAutoAtt[rx] = ananRxAtt(rx);
            m_ananShownFloorOk[rx] = false;
            m_ananAutoClock[rx].invalidate();
            m_ananAutoLoop[rx] = AutoAttLoop{};   // build 295
        }
        m_ananAutoOn[rx] = on;
        qCInfo(lcHl2) << "ANAN AUTO ATT RX" << (rx + 1) << (on ? "on" : "off");
    }
    ananPushAttenuators();
}

// ANAN-100D port (operator, 06.11): the noise floor on the panadapter, the
// AUTO attenuator's base. The drawn trace cannot be one: each bin holds the
// noise of its own bandwidth (Hanning, 1.5 * rate / N: 563 Hz at 384 k /
// 1024, 18 Hz at 48 k / 4096), and a zoomed-out view keeps the PEAK of the
// bins under each pixel. So the floor comes from the raw frame (before AVG
// and before the display resampling):
//  - builds 297/298: the bins on screen (at least 1024) of the spectrum as
//    drawn (after the FFT average), their 20th percentile -- MicronSDR's
//    floor; unmoved until signals fill 80 % of the view (it was the median
//    of the whole band's raw frame);
//  - the mean per bin is referred to 500 Hz: - 10 log10(1.5 rate / N)
//    + 10 log10(500). That holds at any rate, FFT size or zoom.
// The level is the ruler's (the panadapter's dBm, a tone reads its power):
// what reaches the ADC -- not corrected for the attenuator or the S-meter
// options. It is drawn as a line on the panadapter (AnanUiState
// shownFloorDbm) and is what AUTO ATT holds.
void Hl2Backend::ananNoiseLineStep(int rx, const std::vector<float>& rawDbfs, double rateHz,
                                   std::size_t viewFirst, std::size_t viewKeep,
                                   int unsettledLo, int unsettledHi,
                                   const std::vector<float>* frameDbfs)
{
    // Build 491 (operator, 17.11: "NF+ for C and D too, their own threshold
    // with the automatic"): the floor is measured for RX3 / RX4 as well and
    // feeds their Auto AGC. The AUTO attenuator and the own-noise capture
    // stay with RX1 / RX2 (the two ADCs' attenuators).
    const bool overNow = m_keyed || m_radioPtt;
    if (rx >= 0 && rx <= 3 && overNow) {
        m_noiseLineHold[rx].active = true;   // build 1042
        m_noiseLineHold[rx].sinceMs = 0;
    }
    // Build 1044: in DUP the over's frames give the line its over value.
    if (rx < 0 || rx > 3 || rawDbfs.size() < 64 || rateHz <= 0.0 || (overNow && !m_ananDuplex))
        return;
    const std::size_t n = rawDbfs.size();
    // ANAN fork build 297 (operator, 11.11: "the median cannot be the noise
    // floor -- the spectrum is full of strong signals; see how MicronSDR
    // does it"). MicronSDR (Panarama.cpp, after the frame smoothing): the
    // 20th percentile of the VISIBLE spectrum, at least 1024 bins. Strong
    // signals only lift the upper bins, so the statistic holds until they
    // fill 80 % of the view; the median of the whole captured band (before)
    // broke once they filled half of it -- and the band holds more of them
    // than the view. So: the bins on screen (viewFirst / viewKeep, widened
    // to 1024 around their centre, within the DDC's middle 80 %), the 20th
    // percentile of their power. On noise alone a bin's power is
    // exponentially distributed: its 20th percentile is -ln(0.8) = 0.223 of
    // the mean (-6.5 dB) -- divided by that it is the mean noise per bin,
    // so the line still agrees with the S-meter on a quiet band.
    const std::size_t edge = n / 10;
    std::size_t lo = std::min(viewFirst, n);
    std::size_t hi = std::min(viewFirst + viewKeep, n);
    constexpr std::size_t kMinStatBins = 1024;
    if (hi <= lo || hi - lo < kMinStatBins) {
        const std::size_t centre = hi > lo ? (lo + hi) / 2 : n / 2;
        const std::size_t want = std::min(kMinStatBins, n - 2 * edge);
        lo = centre > want / 2 ? centre - want / 2 : 0;
        hi = lo + want;
    }
    lo = std::max(lo, edge);
    hi = std::min(hi, n - edge);
    // ANAN fork build 360 (operator, 13.11: "on a fast pan drag the floor and
    // the spectrum jump up ~15 dB and stay there; with AUTO off it drops at
    // once -- the automatic is computed wrong"). It was: since build 298 the
    // AUTO attenuator was fed the floor of the AVERAGED spectrum (the line as
    // drawn), while its timing (300 ms after a step, 200 ms windows) is that
    // of a measurement which answers at once, as build 295 had it. Whatever
    // disturbs the average then moves the attenuator: after a pan move or a
    // restart of the average the 20th percentile reads up to 6.5 dB low
    // (a single frame's bins are spread wider than averaged ones) -> less
    // attenuation, the band comes up; and the way back was shut, because
    // 500 ms after a step to MORE attenuation the average had followed only
    // part of it, which the loop takes for "the receiver's own noise" and
    // blocks further attenuation -- the floor stayed high.
    // So the loop gets its own measurement again: THIS frame before any
    // averaging. A frame's noise bins are exponentially distributed, their
    // 20th percentile is -ln(0.8) of the mean: the mean noise per bin,
    // referred to 500 Hz. No average, so no unsettled bins, no lag, and
    // nothing a pan move or an FFT AVG setting can shift.
    if (frameDbfs && frameDbfs->size() == n && hi > lo + 16 && rx < 2 && m_ananAutoOn[rx]
        && !m_ananCapture.running) {
        std::vector<float> f(frameDbfs->begin() + static_cast<std::ptrdiff_t>(lo),
                             frameDbfs->begin() + static_cast<std::ptrdiff_t>(hi));
        const std::size_t fk = f.size() / 5;
        std::nth_element(f.begin(), f.begin() + static_cast<std::ptrdiff_t>(fk), f.end());
        if (std::isfinite(f[fk])) {
            static const double kP20ToMeanDb = -10.0 * std::log10(-std::log(0.8));   // 6.49 dB
            if (!m_ananOwnClock.isValid())
                m_ananOwnClock.start();
            ananAutoAttStep(rx,
                            static_cast<double>(f[fk]) + kP20ToMeanDb + m_dbRef.offsetDb()
                                + ananRbwTo500HzDb(rateHz, n) + ananDisplayCalDb(),
                            m_ananOwnClock.elapsed());
        }
    }
    // ANAN fork build 335 (operator, 12.11: "while the panadapter is dragged
    // the floor takes the part drawn in, whose data is not accumulated yet,
    // and goes wrong -- take only accumulated data, as everything else
    // does"). The unsettled bins sit at one edge of the band (Hl2Spectrum::
    // shiftBins); cut them off the side of the window they overlap. If too
    // little is left, this frame gives no floor and the last one stands.
    if (unsettledHi > unsettledLo) {
        const std::size_t ulo = static_cast<std::size_t>(std::max(0, unsettledLo));
        const std::size_t uhi = static_cast<std::size_t>(std::max(0, unsettledHi));
        if (uhi > lo && ulo < hi) {
            if (ulo <= lo)
                lo = std::min(hi, uhi);
            else if (uhi >= hi)
                hi = std::max(lo, ulo);
            else if (ulo - lo >= hi - uhi)
                hi = ulo;   // keep the larger settled side
            else
                lo = uhi;
        }
    }
    if (hi <= lo + 16)
        return;
    // Build 298 (operator, 11.11: "the line is drawn above the noise and
    // reads the same as the S-meter, whose filter is 2.7 kHz -- that is
    // wrong"). The log agreed: the line 2-3 dB under the S-meter in 2.8 kHz,
    // where 500 Hz should be ~7.5 dB under it. The build 297 correction to
    // the MEAN noise power (+6.5 dB over the 20th percentile) put the line
    // above the noise as it is drawn and read. MicronSDR applies none: its
    // floor is the 20th percentile of the SMOOTHED spectrum it draws. So:
    // the spectrum after the FFT average (the caller passes the averaged
    // bins, as drawn), the 20th percentile of the bins on screen, as is.
    std::vector<float> p(rawDbfs.begin() + static_cast<std::ptrdiff_t>(lo),
                         rawDbfs.begin() + static_cast<std::ptrdiff_t>(hi));
    const std::size_t k = p.size() / 5;
    std::nth_element(p.begin(), p.begin() + static_cast<std::ptrdiff_t>(k), p.end());
    if (!std::isfinite(p[k]))
        return;
    const double meanPerBin = std::pow(10.0, 0.1 * static_cast<double>(p[k]));
    if (!(meanPerBin > 0.0))
        return;
    // Kept WITHOUT the meter's calibration (AUTO ATT works on differences);
    // published with it, on the ruler the trace is drawn on.
    const double now = 10.0 * std::log10(meanPerBin) + m_dbRef.offsetDb() + ananRbwTo500HzDb(rateHz, n);
    if (overNow) {   // build 1044: DUP, the over's own value
        ananNoiseLineOverValue(rx, now);
        return;
    }
    if (noiseLineHeldAfterOver(rx, now))   // build 1042
        return;
    // In dB, after the mean was taken in power: smoothing only.
    m_ananShownFloor[rx] = m_ananShownFloorOk[rx] ? 0.8 * m_ananShownFloor[rx] + 0.2 * now : now;
    m_ananShownFloorOk[rx] = true;
    auto& ui = anan::AnanUiState::instance();
    const double calDb = ananDisplayCalDb();
    // Build 357: the line is on the trace's ruler, which on a transverter is
    // the level at its antenna socket (less its RX Gain). The AUTO attenuator
    // below stays on the level at the ADC: its target is where the band noise
    // sits against the converter's own, and a transverter's gain is exactly
    // what it is there to take off.
    ui.shownFloorDbm[rx] = m_ananShownFloor[rx] + calDb - ananXvtrRxGainDb(rx);
    // Build 295: no captured own noise any more (the AUTO attenuator finds it).
    ui.ownFloorDbm[rx] = std::numeric_limits<double>::quiet_NaN();
    ui.shownFloorAtMs[rx] = QDateTime::currentMSecsSinceEpoch();

    if (!m_ananOwnClock.isValid())
        m_ananOwnClock.start();
    const qint64 t = m_ananOwnClock.elapsed();
    // After an own-noise measurement switches the ATT, the frames already in
    // flight still carry the old one: the smoothing starts afresh until then.
    if (t < m_ananNoiseRestartUntilMs[rx])
        m_ananShownFloorOk[rx] = false;
    // The Auto AGC follows the same floor.
    ananAutoAgcStep(rx);
    ananPublishAgcGate(rx);
    ananSubAgcStep(rx);   // build 489
    // Build 307: the BIN button, to this receiver's DSP (again whenever the
    // DSP object is new: a reconnect or a rebuild of the receivers).
    if (Receiver* br = this->rx(rx); br && br->dsp) {
        const bool want = anan::AnanUiState::instance().binaural[rx];
        if (br->dsp != br->binauralDsp || want != br->binauralSent) {
            br->binauralDsp = br->dsp;
            br->binauralSent = want;
            QMetaObject::invokeMethod(br->dsp, "setBinaural", Qt::QueuedConnection, Q_ARG(bool, want));
        }
        // ANAN fork build 717: the applet's graphic EQ, receive side, to this
        // receiver's WDSP equaliser (again whenever the DSP object is new).
        const auto& ui = anan::AnanUiState::instance();
        if (br->dsp != br->geqDsp || ui.graphicEqVersion != br->geqVersion) {
            br->geqDsp = br->dsp;
            br->geqVersion = ui.graphicEqVersion;
            Hl2RxDsp* dsp = br->dsp;
            const bool on = ui.graphicEqOn[0];
            const std::array<double, 8> db = ui.graphicEqDb[0];
            QMetaObject::invokeMethod(dsp, [dsp, on, db] { dsp->setGraphicEq(on, db); },
                                      Qt::QueuedConnection);
        }
    }
    // Build 717: and the transmit side, to the TXA equaliser.
    if (rx == 0)
        ananPushTxGraphicEq();   // build 960: also from the 300 ms UI timer
    if (rx < 2)
        ananOwnNoiseCaptureStep(rx, t);

    // A check against the S-meter (Average, no options): in a 500 Hz filter
    // with no signal in it, the two should agree within about 1 dB.
    if (t - m_ananNoiseLogMs[rx] >= 10000) {
        m_ananNoiseLogMs[rx] = t;
        const Receiver* r = this->rx(rx);
        qCInfo(lcHl2).nospace()
            << "ANAN noise floor RX" << rx + 1 << ": " << QString::number(ui.shownFloorDbm[rx], 'f', 1)
            << " dBm / 500 Hz at the ADC, calibrated (" << n << "-point FFT at " << rateHz << " Hz); S-meter "
            << QString::number(m_ananSMeterRaw[rx] + anan::AnanUiState::instance().sMeterCorrDb, 'f', 1)
            << " dBm calibrated, without ATT/LNA options, filter "
            << (r ? r->filterHighHz - r->filterLowHz : 0) << " Hz, ATT " << ananRxAtt(rx) << " dB";
    }

    // Build 360: the AUTO attenuator runs above, on the frame before averaging.
}

// ANAN fork build 295 (operator, 11.11): the AUTO attenuator of MicronSDR
// (micronsdr.cpp autoAttMeasure / autoAttStep), on our noise floor.
//  - The floor: this frame's noise, dBm / 500 Hz at the ADC (after the
//    attenuator) on the S-meter's calibration -- the user's calibration only
//    moves the scale the target is given on, so it works calibrated or not.
//  - Averaged over windows of at least 200 ms of frames made at the
//    commanded attenuation (kAnanAttSettleMs after each step skipped).
//  - Moves when the average is more than 3 dB (hysteresis) from the target,
//    then goes to within 0.5 dB, at most 6 dB a step.
//  - A step to MORE attenuation that lowered the floor by less than 30 % of
//    the step: the floor is the receiver's own noise and the target below
//    it -- the step is taken back and no more attenuation is added until the
//    floor rises 3 dB or comes below the target. No capture needed.
//  - Not while transmitting, nor for 500 ms after.
void Hl2Backend::ananAutoAttStep(int rx, double floorCalDbm, qint64 t)
{
    AutoAttLoop& L = m_ananAutoLoop[rx];
    if (m_keyed || m_radioPtt
        || (m_sinceUnkey.isValid() && m_sinceUnkey.elapsed() < 500)) {
        L.n = 0;
        return;
    }
    if (t < L.skipUntilMs) {
        L.n = 0;
        return;
    }
    if (L.n == 0) {
        L.acc = 0.0;
        L.winStartMs = t;
    }
    L.acc += floorCalDbm;
    ++L.n;
    if (L.n < 2 || t - L.winStartMs < 200)
        return;
    const double avg = L.acc / L.n;
    L.n = 0;

    const double target = ananAutoAttTargetDbm(rx);
    const double e = avg - target;   // > 0: the floor too high -> more attenuation
    const int att = m_ananAutoAtt[rx];
    auto apply = [&](int next) {
        next = std::clamp(next, 0, ananAttMax());
        if (next == att)
            return false;
        m_ananAutoAtt[rx] = next;
        L.skipUntilMs = t + kAnanAttSettleMs;
        ananPushAttenuators();
        return true;
    };

    if (L.lastStep > 0 && avg - L.lastAvg > -0.3 * L.lastStep) {
        // More attenuation did not lower the floor: our own noise.
        const int back = L.lastStep;
        L.lowBlock = true;
        L.lowBlockAvg = avg;
        L.lastStep = 0;
        L.moving = false;
        qCInfo(lcHl2).nospace() << "ANAN AUTO ATT RX" << rx + 1 << ": " << back
                                << " dB more did not lower the floor (" << QString::number(avg, 'f', 1)
                                << " dBm / 500 Hz) -- the receiver's own noise; back to ATT " << att - back << " dB";
        apply(att - back);
        return;
    }
    L.lastStep = 0;
    if (L.lowBlock && (e <= 0.0 || avg > L.lowBlockAvg + 3.0))
        L.lowBlock = false;

    if (std::abs(e) > 3.0)
        L.moving = true;
    else if (std::abs(e) <= 0.5)
        L.moving = false;
    if (!L.moving)
        return;
    const int step = std::clamp(static_cast<int>(std::lround(e)), -6, 6);
    if (step > 0 && L.lowBlock) {
        L.moving = false;
        return;
    }
    const int next = std::clamp(att + step, 0, ananAttMax());
    if (step == 0 || next == att) {
        L.moving = false;   // within half a dB, or at the end of the range
        return;
    }
    // Build 387 (operator, 14.11: "the attenuator works as it was set before
    // the mode; while a period is being received it is held, as in Micron"):
    // AUTO ATT of the ADC the FTX receiver uses steps only in the gap between
    // the periods -- a step inside one changes the level under the decoder.
    // The step stays wanted (L.moving) and is made when the gap comes.
    if (ftxAttHeld(rx))
        return;
    L.lastAvg = avg;
    L.lastStep = next - att;
    apply(next);
}

bool Hl2Backend::ftxAttHeld(int rx) const
{
    const auto& st = ftx::FtxState::instance();
    if (m_ftxDdc < 0 || !st.levelGap || rx < 0 || rx > 1)
        return false;
    const int ftxAdc = m_ftxDdc <= 1 ? m_ananAdc[m_ftxDdc] : 0;
    return m_ananAdc[rx] == ftxAdc && !st.levelGap();
}

int Hl2Backend::ananAutoAttTargetDbm(int rx) const
{
    return std::clamp(AppSettings::instance()
                          .value(anan::AnanUiState::autoAttTargetKey(rx),
                                 anan::AnanUiState::kAutoAttTargetDefaultDbm)
                          .toInt(),
                      anan::AnanUiState::kAutoAttTargetMinDbm, anan::AnanUiState::kAutoAttTargetMaxDbm);
}

// A bin's noise bandwidth (Hanning: 1.5 bins of rate / N) referred to 500 Hz.
double Hl2Backend::ananRbwTo500HzDb(double rateHz, std::size_t fftSize) noexcept
{
    constexpr double kHanningEnbwBins = 1.5;
    constexpr double kRefBandwidthHz = 500.0;
    if (rateHz <= 0.0 || fftSize == 0)
        return 0.0;
    return 10.0 * std::log10(kRefBandwidthHz / (kHanningEnbwBins * rateHz / static_cast<double>(fftSize)));
}

// The S-meter's calibration, for the panadapter: the operator's correction
// (Setup > Receive) and the model's front-end offset against the 100D --
// not the ATT / LNA options (the panadapter shows what reaches the ADC).
double Hl2Backend::ananDisplayCalDb() const
{
    return anan::AnanUiState::instance().sMeterCorrDb + ananTraits().rxMeterOffsetDb
         - anan::modelTraits(anan::AnanModel::Anan100D).rxMeterOffsetDb;
}

// Build 1018 (operator, 08.12: "the panadapter's level scale does not match
// the S-meter"). The trace is noise-true: a point reads the noise in 500 Hz.
// A steady carrier is not spread like noise: it reads its power plus the
// point's referral to 500 Hz, less what the panadapter's mean per pixel
// column takes off it (a column wider than the point's noise bandwidth), and
// the spectrum reads a tone kToneGainDb above WDSP's dBFS, which the S-meter
// is on. The carrier ruler takes all of that off for a column, so a carrier
// reads what the S-meter reads; the S-meter's ATT / LNA options can apply too.
// Returns what is added to the noise-true trace; publishes the terms the
// marker readout needs (AnanUiState::panRulerDb and its neighbours).
double Hl2Backend::ananPanRulerDb(int ddc, double enbwHz, double viewHz)
{
    auto& ui = anan::AnanUiState::instance();
    const int cols = (ddc >= 0 && ddc < 4) ? ui.panTraceCols[ddc] : 0;
    const double colHz = (cols >= 2 && viewHz > 0.0) ? viewHz / static_cast<double>(cols) : 0.0;
    const double effHz = std::max(enbwHz, colHz);
    const double carrierDb = effHz > 0.0 ? 10.0 * std::log10(effHz / 500.0) - Hl2Spectrum::kToneGainDb : 0.0;
    const double pointDb = enbwHz > 0.0 ? 10.0 * std::log10(enbwHz / 500.0) - Hl2Spectrum::kToneGainDb : 0.0;
    // The S-meter's terms (meterUpdate): the attenuator of the ADC this
    // receiver listens to, the LNA gain while the LNA is on.
    const int smRx = std::clamp(ddc, 0, 1);
    const int att = std::max(0, m_ananAdcAttPushed[std::clamp(m_ananAdc[smRx], 0, 1)]);
    const double attLnaDb = ui.sMeterOffsetDb(att, m_ananLnaPushed == 1) - ui.sMeterCorrDb;
    const double ruler = (ui.panCarrierScale ? carrierDb : 0.0) + (ui.panScaleAttLna ? attLnaDb : 0.0);
    if (ddc >= 0 && ddc < 4) {
        ui.panRulerDb[ddc] = ruler;
        ui.panPointToCarrierDb[ddc] = pointDb;
        ui.panAttLnaDb[ddc] = attLnaDb;
    }
    return ruler;
}

double Hl2Backend::ananXvtrRxGainDb(int ddc) const
{
    const Receiver* r = rx(ddc);
    if (!r)
        return 0.0;
    const anan::Xvtr* x =
        anan::AnanXvtrStore::instance().forRf(r->sliceFreqHz, m_tuningMinHz, m_tuningMaxHz);
    return x ? x->rxGainDb : 0.0;
}

const anan::Xvtr* Hl2Backend::ananTxXvtr() const
{
    const Receiver* t = rx(m_txDdc);
    return t ? anan::AnanXvtrStore::instance().forRf(t->sliceFreqHz, m_tuningMinHz, m_tuningMaxHz)
             : nullptr;
}

double Hl2Backend::ananOwnNoiseOfAdc(int adc) const
{
    adc = std::clamp(adc, 0, 1);
    if (!m_ananOwnNoiseLoaded[adc]) {
        m_ananOwnNoiseLoaded[adc] = true;
        bool ok = false;
        const double v = AppSettings::instance().value(anan::AnanUiState::ownNoiseKey(adc)).toDouble(&ok);
        m_ananOwnNoiseAdc[adc] = ok ? v : std::numeric_limits<double>::quiet_NaN();
    }
    return m_ananOwnNoiseAdc[adc];
}

// The receiver's own noise, on request (Setup > Receive, operator 06.11),
// with the antenna disconnected: every receiver that owns its ADC's
// attenuator goes to ATT 31 dB (what is left after the attenuator is the
// receiver's own noise), the frames still at the old ATT are let through
// (kAnanAttSettleMs), the floor is averaged for kAnanOwnNoiseMeasureMs and
// stored per ADC; then the attenuators go back.
void Hl2Backend::ananOwnNoiseCaptureStep(int rx, qint64 t)
{
    auto& ui = anan::AnanUiState::instance();
    auto& c = m_ananCapture;
    if (!c.running) {
        if (!ui.ownNoiseCaptureRequested)
            return;
        ui.ownNoiseCaptureRequested = false;
        c = {};
        c.running = true;
        c.untilMs = t + kAnanAttSettleMs + kAnanOwnNoiseMeasureMs;
        for (int r = 0; r < 2; ++r) {
            c.wanted[r] = static_cast<int>(m_rx.size()) > r && ananOwnsAtt(r);
            m_ananNoiseRestartUntilMs[r] = t + kAnanAttSettleMs;
        }
        ananPushAttenuators();
        ui.ownNoiseStatus = tr("Measuring (ATT %1 dB)...").arg(ananAttMax());
        qCInfo(lcHl2) << "ANAN own noise: capture, ATT" << ananAttMax() << "dB for"
                      << kAnanAttSettleMs + kAnanOwnNoiseMeasureMs << "ms";
        return;
    }
    if (t < c.untilMs)
        return;
    if (c.wanted[rx] && !c.done[rx] && m_ananShownFloorOk[rx]) {
        c.done[rx] = true;
        const int adc = std::clamp(m_ananAdc[rx], 0, 1);
        const double v = m_ananShownFloor[rx];
        m_ananOwnNoiseAdc[adc] = v;
        m_ananOwnNoiseLoaded[adc] = true;
        auto& st = AppSettings::instance();
        st.setValue(anan::AnanUiState::ownNoiseKey(adc), QString::number(v, 'f', 1));
        st.setValue(anan::AnanUiState::ownNoiseDateKey(adc),
                    QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")));
        st.save();
        c.result += (c.result.isEmpty() ? QString() : QStringLiteral(", "))
                  + tr("ADC%1 %2 dBm / 500 Hz").arg(adc + 1).arg(v + ananDisplayCalDb(), 0, 'f', 1);
        qCInfo(lcHl2).nospace() << "ANAN own noise ADC" << adc + 1 << ": " << QString::number(v, 'f', 1)
                                << " dBm / 500 Hz at the ADC (calibrated "
                                << QString::number(v + ananDisplayCalDb(), 'f', 1) << "), RX" << rx + 1;
    }
    const bool all = (!c.wanted[0] || c.done[0]) && (!c.wanted[1] || c.done[1]);
    if (!all && t < c.untilMs + 1000)
        return;
    c.running = false;
    for (int r = 0; r < 2; ++r)
        m_ananNoiseRestartUntilMs[r] = t + kAnanAttSettleMs;
    ananPushAttenuators();
    ui.ownNoiseStatus = c.result.isEmpty() ? tr("No receive data -- not measured.") : tr("Captured: %1").arg(c.result);
}

int Hl2Backend::ananAutoAttMarginDb(int rx) const
{
    return std::clamp(AppSettings::instance()
                          .value(anan::AnanUiState::autoAttMarginKey(rx), anan::AnanUiState::kAutoAttMarginDefaultDb)
                          .toInt(),
                      0, anan::AnanUiState::kAutoAttMarginMaxDb);
}

double Hl2Backend::agcCeilingFor(const Receiver& r) const
{
    return std::isfinite(r.autoAgcTopDb) ? r.autoAgcTopDb : m_dbRef.agcCeilingDb(r.agcThresholdDb);
}

// Thetis "Auto AGC" (console.cs tmrAutoAGC_Tick -> setAGCThresholdPoint ->
// WDSP SetRXAAGCThresh): every 500 ms on receive, AGC threshold = noise
// floor + offset. SetRXAAGCThresh computes
//   max_gain = out_target / (var_gain * 10^((thresh + 10 log10(BW * size / rate)) / 20))
// with thresh in dBFS per FFT bin and BW the filter width -- the noise in
// the pauses is heard at the same level at any floor and any filter. The
// same law here, on the host, so the ceiling also survives every Config
// rebuild (agcCeilingFor()). out_target and var_gain are WDSP's wcpAGC
// values for this host: out_target = 1.0 * (1 - e^-4) * 0.9999 (n_tau 4),
// var_gain = 10^(slope / 200) with WdspChannel's slope 35.
// The floor (06.11) is the panadapter's noise floor, dBm / 500 Hz at the
// ADC (ananNoiseLineStep), referred back to a 1024-point Hanning bin of the
// DDC rate -- what WDSP's per-bin threshold means; a bin-centred tone reads
// kToneGainDb high in Hl2Spectrum, so that is taken off to get WDSP's dBFS.
namespace {
const double kAnanAgcOutTargetDb = 20.0 * std::log10(1.0 * (1.0 - std::exp(-4.0)) * 0.9999);
constexpr double kAnanAgcVarGainDb = 35.0 / 10.0;   // 20 log10(10^(35 / 200))
}

// ANAN fork build 301 (operator, 11.11: "the gate and the target of the
// regulation are different things, separate them"): the AGC GATE as it is,
// whatever set it -- the inverse of the law in ananAutoAgcStep() applied to
// the gain WDSP actually holds (agcCeilingFor: Auto's, or the manual AGC-T
// law, after the 0..120 dB clamp), on the panadapter's ruler (dBm / 500 Hz
// at the ADC, the meter's calibration). The level of noise whose power in
// the filter equals the knee (WDSP GetRXAAGCThresh's convention). In Auto
// it lands on floor + NF+ unless the gain is clamped. Published with
// gate + gain, so the panadapter can turn a dragged gate back into AGC-T.
void Hl2Backend::ananPublishAgcGate(int rx)
{
    auto& ui = anan::AnanUiState::instance();
    Receiver* r = this->rx(rx);
    if (!r || m_sampleRateHz <= 0
        || r->agcMode.compare(QStringLiteral("off"), Qt::CaseInsensitive) == 0) {
        ui.agcGateDbm[rx] = std::numeric_limits<double>::quiet_NaN();
        return;
    }
    const double bwHz = std::max(50.0, double(std::abs(r->filterHighHz - r->filterLowHz)));
    const double noiseOffsetDb = 10.0 * std::log10(bwHz * 1024.0 / double(m_sampleRateHz));
    const double gatePlusGainDb = kAnanAgcOutTargetDb - kAnanAgcVarGainDb - noiseOffsetDb
                                  + m_dbRef.offsetDb() + Hl2Spectrum::kToneGainDb
                                  + ananRbwTo500HzDb(double(m_sampleRateHz), 1024) + ananDisplayCalDb()
                                  - ananXvtrRxGainDb(rx);   // build 357
    ui.agcGatePlusGainDb[rx] = gatePlusGainDb;
    ui.agcGainAtT0Db[rx] = m_dbRef.agcCeilingDb(0);
    ui.agcGateDbm[rx] = gatePlusGainDb - agcCeilingFor(*r);
    ui.agcGateAtMs[rx] = QDateTime::currentMSecsSinceEpoch();
}

void Hl2Backend::ananAutoAgcStep(int rx)
{
    Receiver* r = this->rx(rx);
    if (!r)
        return;
    // Build 410 (operator, 14.11: "on the way back from FTX I hear the noise
    // come back to where it was"). Log 14.11 20:06-20:16: entering FTX (DIGU:
    // AGC off, followModeAgc) dropped the gain Auto had found (78.5 dB); on
    // the way back it was found anew from a floor still moving after the
    // retune / band / attenuator change (-102.9 -> -91.4 -> -93.4 -> -99.2
    // dBm in 2 s), so the gain went 78.5 -> 67.0 -> 69.0 -> 74.8 dB. The FTX
    // receiver's Auto AGC is frozen now: nothing is dropped, the AGC comes
    // back with the gain it had; then it waits for the floor (below).
    if (rx == m_ftxDdc)
        return;
    auto& ui = anan::AnanUiState::instance();
    const bool wanted = ui.agcAuto[rx] && r->agcMode.compare(QStringLiteral("off"), Qt::CaseInsensitive) != 0;
    if (!wanted) {
        if (std::isfinite(r->autoAgcTopDb)) {
            r->autoAgcTopDb = std::numeric_limits<double>::quiet_NaN();
            ui.agcAutoTopDb[rx] = r->autoAgcTopDb;
            ui.agcAutoT[rx] = -1;
            if (r->dsp)
                QMetaObject::invokeMethod(r->dsp, "setAgc", Qt::QueuedConnection,
                    Q_ARG(int, wdspAgcMode(r->agcMode)), Q_ARG(double, agcCeilingFor(*r)));
            qCInfo(lcHl2) << "ANAN Auto AGC RX" << (rx + 1) << "off, AGC-T" << r->agcThresholdDb;
        }
        return;
    }
    if (!m_ananShownFloorOk[rx] || m_sampleRateHz <= 0)
        return;
    if (m_ananAgcClock[rx].isValid() && m_ananAgcClock[rx].elapsed() < 500)
        return;
    m_ananAgcClock[rx].restart();
    // After FTX: at least 1.5 s, then until the floor has stood within 1 dB
    // for two steps (1 s); 8 s at most.
    if (rx >= 0 && rx < 2 && m_ananAgcHold[rx].isValid() && std::isfinite(r->autoAgcTopDb)) {
        const qint64 held = m_ananAgcHold[rx].elapsed();
        const double f = m_ananShownFloor[rx];
        const bool stable = std::isfinite(m_ananAgcHoldFloor[rx]) && std::abs(f - m_ananAgcHoldFloor[rx]) < 1.0;
        m_ananAgcHoldFloor[rx] = f;
        m_ananAgcHoldStable[rx] = stable ? m_ananAgcHoldStable[rx] + 1 : 0;
        if (held < 1500 || (m_ananAgcHoldStable[rx] < 2 && held < 8000))
            return;
        qCInfo(lcHl2).nospace() << "ANAN Auto AGC RX" << rx + 1 << ": held " << held
                                << " ms after FTX at " << QString::number(r->autoAgcTopDb, 'f', 1)
                                << " dB, floor now " << QString::number(ui.shownFloorDbm[rx], 'f', 1)
                                << " dBm / 500 Hz";
    }
    if (rx >= 0 && rx < 2)
        m_ananAgcHold[rx].invalidate();
    const double kOutTargetDb = kAnanAgcOutTargetDb;
    const double kVarGainDb = kAnanAgcVarGainDb;
    const double bwHz = std::max(50.0, double(std::abs(r->filterHighHz - r->filterLowHz)));
    const double noiseOffsetDb = 10.0 * std::log10(bwHz * 1024.0 / double(m_sampleRateHz));
    const double floorBinDbm = m_ananShownFloor[rx] - ananRbwTo500HzDb(double(m_sampleRateHz), 1024);
    const double floorDbfsBin = floorBinDbm - m_dbRef.offsetDb() - Hl2Spectrum::kToneGainDb;
    const double threshDbfs = floorDbfsBin + double(ui.agcNfOffsetDb[rx]);
    const double top = std::clamp(kOutTargetDb - kVarGainDb - (threshDbfs + noiseOffsetDb), 0.0,
                                  hl2::Hl2DbReference::kAgcCeilingDbMax);
    const bool first = !std::isfinite(r->autoAgcTopDb);
    if (!first && std::abs(top - r->autoAgcTopDb) < 0.5)
        return;
    if (first || std::abs(top - r->autoAgcTopDb) >= 3.0)
        qCInfo(lcHl2).nospace() << "ANAN Auto AGC RX" << rx + 1 << ": floor "
                                << QString::number(ui.shownFloorDbm[rx], 'f', 1) << " dBm / 500 Hz + "
                                << ui.agcNfOffsetDb[rx] << " dB, filter " << int(bwHz) << " Hz -> AGC gain "
                                << QString::number(top, 'f', 1) << " dB (manual AGC-T law "
                                << QString::number(m_dbRef.agcCeilingDb(r->agcThresholdDb), 'f', 1) << ")";
    r->autoAgcTopDb = top;
    ui.agcAutoTopDb[rx] = top;
    // Where the manual AGC-T would give the same gain (the inverse of
    // Hl2DbReference::agcCeilingDb), for the AGC-T slider to show.
    ui.agcAutoT[rx] = static_cast<int>(std::clamp(
        std::lround((top - m_dbRef.agcCeilingDb(0)) / hl2::Hl2DbReference::kAgcCeilingDbPerUnit),
        0L, 100L));
    ui.agcAutoFloorDbm[rx] = ui.shownFloorDbm[rx];   // the noise line, calibrated
    if (r->dsp)
        QMetaObject::invokeMethod(r->dsp, "setAgc", Qt::QueuedConnection,
            Q_ARG(int, wdspAgcMode(r->agcMode)), Q_ARG(double, top));
}

// ANAN fork build 489 (operator, 17.11: "NF+ for the sub receivers: their
// own threshold with the automatic"). The SPLIT VFO of receiver rx hears the
// same band through the same filter, so its Auto AGC uses this receiver's
// noise floor with its own NF+ (AnanUiState unit kAgcSubUnit + receiver);
// with Auto off its own AGC-T sets the gain by the manual law. The gain goes
// to its demodulator only (Hl2RxDsp::setSubAgcGain).
void Hl2Backend::ananSubAgcStep(int rx)
{
    const auto* ids = m_ids.byDdc(rx);
    Receiver* r = this->rx(rx);
    SplitVfo* sp = ids ? splitOfOwner(ids->uiNumber) : nullptr;
    if (!sp || !r || !r->dsp)
        return;
    auto& ui = anan::AnanUiState::instance();
    const int unit = anan::AnanUiState::kAgcSubUnit + ids->uiNumber;
    const bool agcOff = r->agcMode.compare(QStringLiteral("off"), Qt::CaseInsensitive) == 0;
    double top = m_dbRef.agcCeilingDb(sp->agcThresholdDb);
    bool autoNow = false;
    if (ui.agcAuto[unit] && !agcOff && rx >= 0 && rx < 2 && m_ananShownFloorOk[rx] && m_sampleRateHz > 0) {
        const double bwHz = std::max(50.0, double(std::abs(r->filterHighHz - r->filterLowHz)));
        const double noiseOffsetDb = 10.0 * std::log10(bwHz * 1024.0 / double(m_sampleRateHz));
        const double floorBinDbm = m_ananShownFloor[rx] - ananRbwTo500HzDb(double(m_sampleRateHz), 1024);
        const double floorDbfsBin = floorBinDbm - m_dbRef.offsetDb() - Hl2Spectrum::kToneGainDb;
        const double threshDbfs = floorDbfsBin + double(ui.agcNfOffsetDb[unit]);
        top = std::clamp(kAnanAgcOutTargetDb - kAnanAgcVarGainDb - (threshDbfs + noiseOffsetDb), 0.0,
                         hl2::Hl2DbReference::kAgcCeilingDbMax);
        autoNow = true;
    }
    if (autoNow) {
        ui.agcAutoTopDb[unit] = top;
        ui.agcAutoT[unit] = static_cast<int>(std::clamp(
            std::lround((top - m_dbRef.agcCeilingDb(0)) / hl2::Hl2DbReference::kAgcCeilingDbPerUnit),
            0L, 100L));
        ui.agcAutoFloorDbm[unit] = ui.shownFloorDbm[rx];
    } else {
        ui.agcAutoTopDb[unit] = std::numeric_limits<double>::quiet_NaN();
        ui.agcAutoT[unit] = -1;
    }
    if (std::isfinite(sp->agcTopSent) && std::abs(top - sp->agcTopSent) < 0.5)
        return;
    qCInfo(lcHl2).nospace() << "ANAN sub receiver of RX" << rx + 1 << ": AGC gain "
                            << QString::number(top, 'f', 1) << " dB ("
                            << (autoNow ? "Auto, NF+ " : "AGC-T ")
                            << (autoNow ? ui.agcNfOffsetDb[unit] : sp->agcThresholdDb) << ")";
    sp->agcTopSent = top;
    QMetaObject::invokeMethod(r->dsp, "setSubAgcGain", Qt::QueuedConnection, Q_ARG(double, top));
}

void Hl2Backend::pushEffectiveLnaGain()
{
    const int effective = lnaEffectiveDb();
    m_dbRef.setLnaGainDb(effective);
    if (m_metis)
        QMetaObject::invokeMethod(m_metis, "setLnaGainDb", Qt::QueuedConnection,
            Q_ARG(int, effective));
    // The AGC ceiling moves in lockstep with the LNA: WDSP's max gain applies
    // post-LNA, so Hl2DbReference::agcCeilingDb() refers the operator's
    // antenna-referred setting. The operator's 0..100 is not touched, so no
    // slice change is emitted. Queued per receiver because the DSP lives on the
    // I/O thread; receivers without DSP pick it up when their Config is built.
    for (const auto& r : m_rx) {
        if (!r.dsp)
            continue;
        QMetaObject::invokeMethod(r.dsp, "setAgc", Qt::QueuedConnection,
            Q_ARG(int, wdspAgcMode(r.agcMode)),
            Q_ARG(double, agcCeilingFor(r)));
        // The squelch gate is referred to the LNA the same way.
        pushSquelch(r);
    }
    // Echo what the hardware actually took, to every pan — a slider that
    // asked for something outside the register's range finds out here, and so
    // does an operator whose gain is being held down by an automatic control.
    // ANAN-100D port: attenuation is per ADC / per receiver.
    m_ananPanEcho.clear();
    ananPushAttenuators();
}

void Hl2Backend::rememberCurrentBandState()
{
    if (m_currentBandKey.isEmpty())
        return;
    m_lnaDbByBand.insert(
        m_currentBandKey,
        AetherSDR::hl2::bandMemoryWriteback(
            m_lnaGainDb, m_lnaSessionPin,
            m_lnaDbByBand.contains(m_currentBandKey),
            m_lnaDbByBand.value(m_currentBandKey)));
    if (!m_currentPowerKey.isEmpty())   // build 451: drive is per mode group
        m_driveByBand.insert(m_currentPowerKey, m_rfPowerPercent);
}

void Hl2Backend::applyPerBandStateFor(double freqHz, const char* reason)
{
    const QString newBand = hl2::bandKeyForHz(freqHz);
    if (newBand == m_currentBandKey) {
        return;
    }
    // Leaving a band records the operator's values under the OLD key; the new
    // band gets what it remembered (or the defaults). nigelfenton's RFC
    // review: the drive that makes 5 W on 80 m is not polite on 10 m, so a
    // band change must never carry the old band's drive along.
    rememberCurrentBandState();
    // Clear only AFTER writeback preserves the start band. Later bands must
    // record their own gains normally.
    m_lnaSessionPin = false;
    const QString oldBand = m_currentBandKey;
    m_currentBandKey = newBand;

    // A band with no entry of its own comes up on the SHIPPED default, never on
    // a persisted one (#5829): the document key that used to sit here could not
    // be written by anything and so could never be corrected either.
    const int lna = qBound(gainMinDb(),
                           m_lnaDbByBand.value(newBand, gainDefaultDb()),
                           gainMaxDb());
    if (lna != m_lnaGainDb)
        applyLnaGainDb(lna);

    // Build 451 (operator, 16.11): drive and TUNE power are no longer per
    // band but per mode group (applyPowerGroupFor): band buttons, memories and
    // quick memories change the band and must not change the power.

    qCInfo(lcHl2) << "HL2 band memory (" << reason << "):" << oldBand << "->"
                  << newBand << "lna" << m_lnaGainDb << "dB";
    notifyOperatingStateChanged();
}

QString Hl2Backend::powerGroupKey(const QString& mode)
{
    // The tuning step's groups (RadioModel, build 445).
    const QString m = mode.toUpper();
    QString g = QStringLiteral("DIGI");
    if (m == QLatin1String("USB") || m == QLatin1String("LSB"))
        g = QStringLiteral("SSB");
    else if (m.startsWith(QLatin1String("CW")))
        g = QStringLiteral("CW");
    else if (m == QLatin1String("AM") || m == QLatin1String("SAM") || m == QLatin1String("DSB")
             || m == QLatin1String("DRM"))
        g = QStringLiteral("AM");
    else if (m == QLatin1String("FM") || m == QLatin1String("NFM") || m == QLatin1String("FMN")
             || m == QLatin1String("WFM") || m == QLatin1String("WBFM") || m == QLatin1String("DFM"))
        g = QStringLiteral("FM");
    return QStringLiteral("mode:") + g;
}

void Hl2Backend::applyPowerGroupFor(const QString& mode, const char* reason)
{
    // Build 451: leaving a mode group records its drive (TUNE power is
    // recorded as it changes); entering one applies what it remembered. A
    // group never set keeps the drive (the band is the same, so no safety
    // floor is needed) unless a baseline exists; TUNE likewise.
    const QString key = powerGroupKey(mode);
    if (key == m_currentPowerKey)
        return;
    if (!m_currentPowerKey.isEmpty())
        m_driveByBand.insert(m_currentPowerKey, m_rfPowerPercent);
    const QString oldKey = m_currentPowerKey;
    m_currentPowerKey = key;
    const int drive = m_driveByBand.value(key, m_driveDefaultPercent);
    if (drive >= 0 && drive != m_rfPowerPercent) {
        m_applyingBandMemory = true;
        setTxPower(drive);
        m_applyingBandMemory = false;
        TransmitDelta delta;
        delta.rfPower = drive;
        emit transmitChanged(delta);
    }
    applyTuneMemoryFor(key);
    qCInfo(lcHl2) << "Power by mode group (" << reason << "):" << oldKey << "->" << key
                  << "drive" << m_rfPowerPercent << "% tune" << m_tunePowerPercent << '%';
    notifyOperatingStateChanged();
}

void Hl2Backend::notifyOperatingStateChanged()
{
    emit operatingStateChanged();
}

void Hl2Backend::pushInitialState()
{
    // The HL2 has no readable state: every register keeps whatever the last
    // session wrote. Anything the radio cannot be asked for must be asserted
    // here, or the UI shows something the hardware is not doing (e.g. the TX
    // NCO must follow the TX receiver, not the previous session's frequency).
    if (const Receiver* txRx = rx(m_txDdc))
        setTxFrequency(txRx->sliceFreqHz);

    // NOT the drive level. connectRadio() already asserts a safe 0 before the
    // link comes up, and by the time this runs RadioModel has pushed the
    // operator's actual RF power — emit connected() above is synchronous, so
    // resetting here silently undid it and the radio transmitted at drive 0
    // with the PA disabled. Caught by measurement: forward power went to 0.

    // Derive each receiver's passband from its mode (#4484): the 150..3000
    // defaults match no mode, so connect would leave USB with DIGU's passband.
    // Outside the dsp guard because these are the backend's own published
    // values. Every receiver, since each has its own mode. Once per connect,
    // not per linkUp: MetisClient re-emits linkUp after EP6 silence, and
    // re-deriving then would discard an operator's filter edit.
    if (!m_passbandDerivedThisConnect) {
        for (Receiver& r : m_rx) {
            const auto [pbLowHz, pbHighHz] = defaultPassbandForMode(r.mode);
            r.filterLowHz = pbLowHz;
            r.filterHighHz = pbHighHz;
        }
        // RFC #4603 PR 3, reconciled with #4484 (Ozy311's review catch): a
        // RESTORED mode+passband overrides the derivation — but only as a
        // pair. Restoring the mode alone re-derives its passband, and a
        // restored passband applies on top of its restored mode, so mode and
        // passband can never disagree — the invariant #4484 exists for. Runs
        // under the same once-per-connect guard, so an EP6 glitch's re-linkUp
        // cannot re-assert day-old state over the operator's live edits.
        if (m_haveRestoredState) {
            if (Receiver* txRx = rx(m_txDdc)) {
                if (!m_restoredState.mode.isEmpty()) {
                    // A restore into DIGU/DIGL runs AGC off, as a mode click
                    // does; the loop below pushes it to the DSP.
                    const QString previousMode = txRx->mode;
                    txRx->mode = m_restoredState.mode;
                    followModeAgc(*txRx, previousMode, digiAgcMode());
                    const auto [pbLowHz, pbHighHz] =
                        defaultPassbandForMode(txRx->mode);
                    txRx->filterLowHz = pbLowHz;
                    txRx->filterHighHz = pbHighHz;
                }
                if (m_restoredState.filterLowHz != 0.0
                    || m_restoredState.filterHighHz != 0.0) {
                    txRx->filterLowHz =
                        static_cast<int>(m_restoredState.filterLowHz);
                    txRx->filterHighHz =
                        static_cast<int>(m_restoredState.filterHighHz);
                }
            }
            // The start band's remembered drive, as a SETPOINT (never keys —
            // applyDrive() stays behind the TX gate). Echoed upward as a
            // normalized delta so TransmitModel and the UI agree with the
            // register. After RadioModel's own connect-time power push, so
            // the remembered per-band value wins over the session default.
            const int drive =
                m_driveByBand.value(m_currentPowerKey, m_driveDefaultPercent);
            if (drive >= 0) {
                m_applyingBandMemory = true;
                setTxPower(drive);
                m_applyingBandMemory = false;
                TransmitDelta delta;
                delta.rfPower = drive;
                emit transmitChanged(delta);
            }
            // The start band's TUNE power, re-echoed for the same reason.
            if (m_tunePowerPercent >= 0) {
                TransmitDelta delta;
                delta.tunePower = m_tunePowerPercent;
                emit transmitChanged(delta);
            }
        }
        m_passbandDerivedThisConnect = true;
    }

    for (Receiver& r : m_rx) {
        if (!r.dsp)
            continue;
        const auto [dspLo, dspHi] = dspFilterHz(r);
        QMetaObject::invokeMethod(r.dsp, "setMode", Qt::QueuedConnection,
            Q_ARG(WdspChannel::Mode, modeFromString(r.mode)));
        QMetaObject::invokeMethod(r.dsp, "setFilter", Qt::QueuedConnection,
            Q_ARG(double, dspLo), Q_ARG(double, dspHi));
        // Restoring straight into CW gets its BFO here. addReceiver() already
        // set a shift, but from the mode the receiver was CONSTRUCTED with —
        // and the restored mode arrives after that.
        QMetaObject::invokeMethod(r.dsp, "setShift", Qt::QueuedConnection,
            Q_ARG(double, rxShiftHz(r)));
        // The AGC, for the same reason as the three above: the channel was
        // opened by buildReceivers() BEFORE the restore ran, so it is sitting
        // on Config's med/65 whatever the receiver now says. Pushing r's own
        // live values (not m_restoredState) makes this idempotent — a
        // mid-session linkUp after an EP6 glitch re-asserts what the operator
        // currently has rather than replaying day-old state over their edits,
        // which is the rule the passband derivation guard exists to enforce.
        QMetaObject::invokeMethod(r.dsp, "setAgc", Qt::QueuedConnection,
            Q_ARG(int, wdspAgcMode(r.agcMode)),
            Q_ARG(double, agcCeilingFor(r)));
        // Unmute, and stamp the gate for the same reason the two setters do:
        // this is a third site that asks a muted chain to start sampling again.
        // Harmless when nothing was muted — only the false->true edge moves it.
        m_sliceSampling.setRequested(true, hl2::steadyNowNs());
        QMetaObject::invokeMethod(r.dsp, "setAudioMuted", Qt::QueuedConnection,
            Q_ARG(bool, false));
        // The notch axis, which is measured from the NCO and defaults to ZERO.
        // Miss this and a notch is placed ~10 MHz outside the passband, where
        // WDSP finds no notch to apply and simply builds an unnotched filter —
        // no error, no notch, and a `notch list` that reports it as present.
        // createPanadapter() seeded the receivers it creates; the ones built at
        // connect need it too, which is the whole set on a normal session.
        seedNotches(r);
        // Same reasoning for the blanker: a fresh Hl2RxDsp opens with it off,
        // so a reconnect into a session that had it on would leave the slice's
        // NB button lit over a chain that is not blanking anything.
        pushNoiseBlanker(r);
        // And the panadapter averaging, for the same reason.
        pushPanAveraging(r);
        pushSquelch(r);
        pushApf(r);
        pushAnf(r);
        pushAgcOffLevel(r);
    }
    if (m_txDsp) {
        const Receiver* txRx = rx(m_txDdc);
        QMetaObject::invokeMethod(m_txDsp, "setMode", Qt::QueuedConnection,
            Q_ARG(WdspChannel::Mode,
                  modeFromString(txRx ? txRx->mode : QStringLiteral("USB"))));
        QMetaObject::invokeMethod(m_txDsp, "reset", Qt::QueuedConnection);
    }

    // This radio's remembered mic level, staged by applyRestoredState() for one
    // connect-time application. Applied here because m_txDsp is built by
    // connectRadio(), and after RadioModel::setupBackend()'s slider re-assert.
    // Sentinel -1 = nothing stored; the seam's value stands. transmitChanged
    // echoes it so the slider matches the modulator.
    if (m_restoredMicLevel >= 0) {
        // Consume before publishing anything. MetisClient may emit linkUp again
        // after transient EP6 silence without a new connectRadio(); replaying
        // this disk value then would overwrite the operator's newer live move.
        const int restoredMicLevel = m_restoredMicLevel;
        m_restoredMicLevel = -1;
        setMicGain(restoredMicLevel);
        TransmitDelta delta;
        delta.micLevel = restoredMicLevel;
        emit transmitChanged(delta);
        qCInfo(lcHl2) << "HL2: restored mic level" << restoredMicLevel;
    }
    // Pan zoom limits: the widest rate the running receivers can share.
    const int widestHz = widestRateForReceiversHz();
    for (const auto& ids : m_ids.all()) {
        emit panBandwidthLimitsChanged(
            ids.panId,
            ananMinViewHz() / 1.0e6,   // build 226: the zoom's real floor (setPanBandwidth)
            static_cast<double>(widestHz) / 1.0e6);
    }

    // What the RF Gain slider is allowed to ask for, and where it currently
    // sits. Pushed here for the same reason as everything else in this
    // function: the model's default is Flex's -8..+32 in 8 dB steps, learned
    // from a "display pan rfgain_info" command that answers nothing on this
    // radio, so without this the slider would misrepresent both the range and
    // the resolution of the AD9866's LNA.
    //
    // To every pan, because the LNA is radio-wide: each pane's slider must show
    // the same range and the same value, since they all drive one register.
    for (const auto& ids : m_ids.all()) {
        emit panRfGainInfoChanged(ids.panId,
                                  gainMinDb(), gainMaxDb(), kLnaGainStepDb);
        emit panRfGainChanged(ids.panId, lnaEffectiveDb());
    }

    // Keying state is ours, not the radio's: a reconnect must never come up
    // keyed because the previous session ended mid-transmission. The radio's own
    // PTT is re-read from the first EP6 frame after this.
    m_keyed = false;
    m_keyedIo.store(false, std::memory_order_relaxed);
    if (m_txEngine)
        m_txEngine->setKeyed(false);
    if (m_ps)
        m_ps->setKeyed(false, false);
    m_radioPtt = false;
    publishTransmitState();
    m_tuning = false;
    RttyTx::instance().setTuneHold(false);   // build 1109
    m_tuneOperation = {};
    cancelTxTail();
    m_rfDriveOwed = false;
    // BELT AND BRACES, and named as such rather than dressed up: the bit lives
    // in MetisClient, which clears it in start(), so on the path that matters
    // this is redundant. It is here because this function is the one place that
    // states what a fresh transport starts as, and a reader checking whether
    // the tune request is part of that should find it listed with the rest.
    applyAtuTuneRequest(false);
    if (m_lastTxOperation.permitsCleanup()) {
        setKeying(false, m_lastTxOperation);
    }
    // Release the receive-audio hold too, AFTER the cleanup unkey above so the
    // unmute never posts ahead of a queued MOX-off (#5497). Unconditional
    // because the setKeying(false) above is conditional and nothing else would
    // reopen the gate; the T/R turnaround it covered belongs to the old link.
    if (m_unkeyUnmuteTimer) {
        m_unkeyUnmuteTimer->stop();
    }
    applyRxAudioMute(false);
    // A fresh transport starts unkeyed by construction; an old connection's
    // stop must not be queued into it with a newly acquired operation.
}

void Hl2Backend::defineMeters()
{
    // Indices are ours to choose — nothing on the HL2 assigns meter ids, unlike
    // Flex where they come from the radio's meter manifest. They only have to be
    // stable and unique within this backend.
    auto def = [this](int index, const QString& source, const QString& name,
                      const QString& unit, double low, double high,
                      const QString& desc) {
        MeterDef d;
        d.index = index;
        d.source = source;
        d.name = name;
        d.unit = unit;
        d.low = low;
        d.high = high;
        d.description = desc;
        emit meterDefined(d);
    };

    def(1, QStringLiteral("SLC"), QStringLiteral("LEVEL"),   QStringLiteral("dBm"),
        -140.0, 0.0,   QStringLiteral("Receive signal level"));
    // The two directional meters are labelled uncalibrated in their own
    // descriptions, which is where the honesty has to live: the VALUE looks
    // exactly like a calibrated one, so nothing about the number itself warns
    // the operator. See directionalWatts().
    //
    // The upper bound is 41 dBm rather than Flex's 50: that is ~12.6 W, a
    // little above the top of the reference curve. A 50 dBm (100 W) scale would
    // leave every real HL2 reading in the bottom tenth of the meter.
    def(2, QStringLiteral("TX"),  QStringLiteral("FWDPWR"),  QStringLiteral("dBm"),
        0.0, 41.0,     QStringLiteral("Forward power, peak estimate (uncalibrated)"));
    def(3, QStringLiteral("TX"),  QStringLiteral("REFPWR"),  QStringLiteral("dBm"),
        0.0, 41.0,     QStringLiteral("Reflected power (uncalibrated)"));
    def(4, QStringLiteral("TX"),  QStringLiteral("SWR"),     QStringLiteral("SWR"),
        1.0, 10.0,     QStringLiteral("Standing wave ratio"));
    def(5, QStringLiteral("RAD"), QStringLiteral("PATEMP"),  QStringLiteral("degC"),
        0.0, 100.0,    QStringLiteral("PA temperature"));
    def(6, QStringLiteral("TX"),  QStringLiteral("MICPEAK"), QStringLiteral("dBFS"),
        -100.0, 0.0,   QStringLiteral("Microphone peak"));
    // The post-ALC audio peak, before the modulator. Named ALC because that is
    // the name MeterModel binds to its swAlc() accessor, which the Phone/CW
    // applet's ALC gauges read: the meter is defined by what consumes it, not
    // by which stage produces it.
    def(7, QStringLiteral("TX"),  QStringLiteral("ALC"),     QStringLiteral("dBFS"),
        -100.0, 0.0,   QStringLiteral("Post-ALC audio peak, before the modulator"));
    // Speech-processor gain reduction, as a POSITIVE amount of compression in
    // dB — the sign convention MeterModel's COMPPEAK path already expects, and
    // the opposite of ClientComp::gainReductionDb()'s own (which is <= 0).
    //
    // sourceIndex is left at its default 0, which is below MeterModel's
    // kMinTxWaveformSourceIndex of 8, so this lands in the by-slice map under
    // the implicit slice rather than the explicit TX-waveform map. That is the
    // right bucket for a radio with one transmitter: the Flex form of this meter
    // is per-waveform-slice, and there is no such thing here.
    def(8, QStringLiteral("TX"),  QStringLiteral("COMPPEAK"), QStringLiteral("dB"),
        0.0, 25.0,     QStringLiteral("Speech processor compression"));
    // ALC gain, the companion to meter 7 (post-ALC level): how hard the stage
    // is working. Top is 0 dB because the ALC only reduces. Bottom -20 dB is a
    // presentation floor (reduction is unbounded; worst recorded is -21.41 dB
    // on a full-scale block). sourceIndex 0 as for COMPPEAK: one transmitter.
    def(9, QStringLiteral("TX"),  QStringLiteral("ALCGAIN"), QStringLiteral("dB"),
        -20.0, 0.0,    QStringLiteral("Gain the ALC is applying"));
    // ANAN-100D port: supply rail from the P2 status packet. "+13.8A" is the
    // name MeterModel binds to supplyVolts(), which Radio Vitals (MTR) shows.
    def(10, QStringLiteral("RAD"), QStringLiteral("+13.8A"), QStringLiteral("Volts"),
        0.0, ananTraits().volts == anan::VoltsSource::PaUserAdc0 ? 60.0 : 20.0,
        ananTraits().volts == anan::VoltsSource::PaUserAdc0 ? QStringLiteral("PA voltage")
                                                             : QStringLiteral("Supply voltage"));
    // ANAN-7000DLE/8000DLE/G2/G2E: PA drain current (the status bar's "Id").
    if (ananTraits().hasAmps)
        def(11, QStringLiteral("RAD"), QStringLiteral("PACURRENT"), QStringLiteral("Amps"),
            0.0, 50.0, QStringLiteral("PA drain current"));
}

void Hl2Backend::publishTelemetry(const Hl2Telemetry& t)
{
    // Fwd/rev power are uncalibrated ADC counts, so they are never published
    // as FWDPWR dBm. SWR is a ratio of linearized readings (swrFromRaw() via
    // detectorVolts(), #4578), and only meaningful with real forward power:
    // below kMinForwardCountsForSwr (MetisProtocol.h, shared with Radio Health)
    // noise drives the ratio to 255.99:1.
    std::optional<double> protectSwr;   // build 1072
    if (t.forwardPowerRaw && t.reversePowerRaw
        && *t.forwardPowerRaw >= kMinForwardCountsForSwr) {
        if (const auto swr = couplerSwr(*t.forwardPowerRaw, *t.reversePowerRaw)) {
            emit meterUpdate(QStringLiteral("TX:SWR"), *swr);
            protectSwr = *swr;
        }
    }
    // Forward/reverse power through directionalWatts()'s uncalibrated reference
    // curve; raw counts are logged too, for future per-unit calibration.
    // MetisClient paces telemetry at kTelemetryMinIntervalMs. Forward power is
    // published through the peak hold; see kFwdPeakReleaseAlpha.
    if (t.forwardPowerRaw) {
        // Keyed: the window's loudest RADDR-1 sample, since the radio reports
        // ~190 a second and the last one misses speech peaks. Unkeyed: the
        // last value, because a maximum of noise samples would sit above the
        // no-carrier floor MeterModel snaps to zero on.
        const int fwdRaw = (m_keyed && t.forwardPowerPeakRaw)
            ? *t.forwardPowerPeakRaw : *t.forwardPowerRaw;
        const double instantW = couplerWatts(fwdRaw);
        // The hold applies only while keyed. Unkeyed, the reading must fall to
        // zero on the same schedule REFPWR does — MeterModel snaps its own
        // forward-power filter to zero the moment a no-carrier sample arrives,
        // and a hold that outlived the transmission would keep re-arming it,
        // leaving the gauge claiming power out of a radio that has stopped.
        // ANAN-100D port (operator, 31.10: "the power meter accumulates and
        // decays slowly -- show what the radio sends, it already has a peak
        // detector"): no hold here.
        m_fwdPeakWatts = ananFwdDisplayWatts(instantW);
        // Build 231 (users: "the power meter jumps"): the transport sends the
        // window's peak 25 times a second (was the last sample, 10 a second).
        // Build 232 (operator): a 250 ms peak detector -- the highest of the
        // last 250 ms of those peaks -- and the gauge glides to it (80 ms time
        // constant, both ways) instead of stepping between readings.
        if (m_keyed) {
            constexpr qint64 kFwdPeakWindowMs = 250;
            constexpr double kFwdGlideTauS = 0.08;
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            m_fwdPeakHist.emplace_back(now, m_fwdPeakWatts);
            while (!m_fwdPeakHist.empty() && now - m_fwdPeakHist.front().first > kFwdPeakWindowMs)
                m_fwdPeakHist.pop_front();
            double target = 0.0;
            for (const auto& [ms, w] : m_fwdPeakHist)
                target = std::max(target, w);
            const double dt = std::max(1, t.adcWindowMs) / 1000.0;
            if (m_fwdMeterW <= 0.0)
                m_fwdMeterW = target;
            else
                m_fwdMeterW += (target - m_fwdMeterW) * (1.0 - std::exp(-dt / kFwdGlideTauS));
        } else {
            m_fwdPeakHist.clear();
            m_fwdMeterW = m_fwdPeakWatts;
        }
        emit meterUpdate(QStringLiteral("TX:FWDPWR"), wattsToDbm(m_fwdMeterW));
        m_fwdMetersLive = true;   // build 857
        // Build 1072: PA protection, on the displayed forward watts (the
        // calibrated reading Max Level and the power threshold are in).
        paProtectTick(protectSwr, m_fwdPeakWatts);
    } else if (m_fwdMetersLive && !m_keyed) {
        // ANAN fork build 857 (operator, 27.11: "the TX meter keeps the value
        // and jumps straight to it on the next transmission, even when the
        // power is much lower -- reset its accumulator after the
        // transmission"). The transport sends no coupler readings unkeyed, so
        // the last reading of the over (often after the unkey, from the RF
        // tail) stayed in the meters and opened the next over. Once the
        // readings stop: zero power and an empty peak detector.
        m_fwdMetersLive = false;
        m_fwdPeakWatts = 0.0;
        m_fwdMeterW = 0.0;
        m_fwdPeakHist.clear();
        emit meterUpdate(QStringLiteral("TX:FWDPWR"), wattsToDbm(0.0));
        emit meterUpdate(QStringLiteral("TX:REFPWR"), wattsToDbm(0.0));
    }
    if (t.reversePowerRaw)
        emit meterUpdate(QStringLiteral("TX:REFPWR"),
                         wattsToDbm(couplerRevWatts(*t.reversePowerRaw)));
    if (t.forwardPowerRaw && (*t.forwardPowerRaw != m_lastFwdRaw)) {
        m_lastFwdRaw = *t.forwardPowerRaw;
        // The sample count shows whether the RADDR-1 stream itself is thin
        // (~19 per 100 ms is healthy at 48 kHz); adcWindowMs is stamped at the
        // same emit, so it is this window's real length.
        qCDebug(lcHl2Tx) << "HL2 directional: fwd" << *t.forwardPowerRaw
                         << "rev" << t.reversePowerRaw.value_or(-1)
                         << "-> fwd" << couplerWatts(*t.forwardPowerRaw) << "W"
                         << "(uncalibrated reference curve);"
                         << "window peak" << t.forwardPowerPeakRaw.value_or(-1)
                         << "of" << t.forwardPowerSamples << "RADDR-1 samples ("
                         << t.forwardPowerSkipped << "skipped) in"
                         << t.adcWindowMs << "ms";
    }
    m_fwdTotalResponses += static_cast<quint64>(t.forwardPowerSamples)
                           + static_cast<quint64>(t.forwardPowerSkipped);
    m_fwdTotalSkipped += static_cast<quint64>(t.forwardPowerSkipped);
    // The radio's TX IQ FIFO: `fill` is the top 7 bits of the gateware's DSIQ
    // level (0-127, not a sample count); `pacingFault` is the one flag for both
    // underrun and blocked writes. It cannot see a dry client queue
    // (MetisClient::m_txIq): EP2 frames are still full-size, zero-filled. That
    // fault has its own counters (MetisClient::txUnderflowPackets,
    // ::txUnderflowSamples, ::txOverflowSamples).
    if (m_keyed && t.txFifoFillMsbs)
        qCDebug(lcHl2Tx) << "HL2 fifo: fill" << *t.txFifoFillMsbs << "/127"
                         << "pacingFault" << t.txFifoRecovery.value_or(false);
    if (t.temperatureRaw) {
        const double c = temperatureCelsius(*t.temperatureRaw);
        // The instrumentation ADC's low bits are noisy enough that the displayed
        // temperature flickered by a degree with the radio sitting idle. A
        // single pole settles it; heating and cooling are both slow, so unlike
        // the S-meter this one has no reason to attack faster than it decays.
        m_paTempC = m_havePaTemp ? (kPaTempAlpha * c + (1.0 - kPaTempAlpha) * m_paTempC)
                                 : c;
        m_havePaTemp = true;
        emit meterUpdate(QStringLiteral("RAD:PATEMP"), m_paTempC);
    }

    if (ananTraits().volts == anan::VoltsSource::PaUserAdc0 && t.paVoltsRaw) {
        // ANAN-7000DLE/8000DLE/G2/G2E: the PA rail on User ADC0, a
        // (22 k + 1 k) / 1.1 k divider into the slow ADC (Thetis
        // convertToVolts; deskHPSDR: 3.3 V on the G2E, 5 V elsewhere).
        const double volts = *t.paVoltsRaw / 4095.0 * ananTraits().userAdcRefVolts * (23.0 / 1.1);
        m_paVolts = m_havePaVolts ? (0.2 * volts + 0.8 * m_paVolts) : volts;
        if (!m_havePaVolts)
            qCInfo(lcHl2) << "ANAN: PA volts ADC raw" << *t.paVoltsRaw << "->" << volts << "V";
        m_havePaVolts = true;
        emit meterUpdate(QStringLiteral("RAD:+13.8A"), m_paVolts);
    } else if (t.supplyVoltsRaw) {
        // V = raw / 4095 * 3.3 at the ADC pin (P2 spec, Appendix A), times the
        // board's divider -- Thetis uses (4.7 k + 0.82 k) / 0.82 k. Trimmed by
        // "AnanSupplyVoltsScale" (read once) if a voltmeter disagrees.
        static const double kScale = [] {
            const double v = AppSettings::instance()
                .value(QStringLiteral("AnanSupplyVoltsScale"), (4.7 + 0.82) / 0.82).toDouble();
            return (v > 0.5 && v < 50.0) ? v : (4.7 + 0.82) / 0.82;
        }();
        const double volts = *t.supplyVoltsRaw / 4095.0 * 3.3 * kScale;
        m_supplyVolts = m_haveSupplyVolts ? (0.2 * volts + 0.8 * m_supplyVolts) : volts;
        if (!m_haveSupplyVolts)
            qCInfo(lcHl2) << "ANAN: supply ADC raw" << *t.supplyVoltsRaw << "->" << volts << "V";
        m_haveSupplyVolts = true;
        emit meterUpdate(QStringLiteral("RAD:+13.8A"), m_supplyVolts);
    }

    if (ananTraits().hasAmps && t.paAmpsRaw) {
        // PA drain current, User ADC1 (Thetis convertToAmps):
        // A = (raw * Vref[mV] / 4095 - voff) / sens.
        const auto& tr = ananTraits();
        const double mv = *t.paAmpsRaw * tr.userAdcRefVolts * 1000.0 / 4095.0;
        const double amps = std::max(0.0, (mv - tr.ampVoffMv) / tr.ampSensMvPerA);
        m_paAmps = m_havePaAmps ? (0.3 * amps + 0.7 * m_paAmps) : amps;
        m_havePaAmps = true;
        emit meterUpdate(QStringLiteral("RAD:PACURRENT"), m_paAmps);
    }

    m_telemetry = t;
    // THE RATE, ACCUMULATED RATHER THAN SAMPLED. The edge counter below sees
    // this flag at 10 Hz; these two came off every EP6 frame in MetisClient's
    // receive loop, which is the only place the ~190 Hz observation still
    // exists. Nothing here drives anything -- they are published and that is
    // all -- but they are what an operator needs to watch the input on a live
    // antenna before deciding whether an automatic loop is worth arming.
    m_adcWindowSamples = t.adcSamples;
    m_adcOverloadWindowSamples = t.adcOverloadSamples;
    m_adcWindowMs = t.adcWindowMs;
    publishFrontEndOverload();
    if (t.adcSamples > 0) {
        m_adcTotalSamples += static_cast<quint64>(t.adcSamples);
        m_adcTotalOverloadSamples += static_cast<quint64>(t.adcOverloadSamples);
        // Restarted only on a window that CARRIED observations. A telemetry
        // update with an empty denominator is not evidence that the converter
        // was looked at, so it must not refresh the age of the last look.
        m_adcWindowClock.start();
    }
    if (t.adcOverload && *t.adcOverload != m_adcOverload) {
        m_adcOverload = *t.adcOverload;
        if (m_adcOverload)
            ++m_adcOverloadAssertions;
    }
    // Rate-limited, not just edge-gated: the comparator chatters on a strong
    // band, so nearly every sample is an edge. Outside the edge test so a burst
    // that stops still reports its tally on time. The count is reported because
    // the rate is the severity.
    const AetherSDR::hl2::AdcOverloadWarn w = AetherSDR::hl2::adcOverloadWarn(
        m_adcOverloadAssertions,
        m_adcOverloadClock.isValid(),
        m_adcOverloadClock.isValid() ? m_adcOverloadClock.elapsed() : 0,
        kAdcOverloadWarnIntervalMs);
    if (w.warn) {
        // What the aggregate branch does NOT mean. It is not "this is the first
        // overload ever" — it is "exactly one assertion was seen in this
        // window". That lone assertion may have arrived at any point since the
        // window opened, so a bare message can lag the event by up to
        // kAdcOverloadWarnIntervalMs. Accepted deliberately: it is the cost of
        // the rate limit, one assertion is a hint rather than an emergency, and
        // an isolated overload after a quiet period still reports immediately
        // because the clock is long expired by then.
        if (w.aggregate) {
            // noquote + one composed string: streaming "(" as its own item makes
            // QDebug insert a space after it and print "( 51 times in 10000 ms)".
            qWarning().noquote()
                << "Hl2Backend: ADC OVERLOAD — reduce LNA gain or attenuate"
                << QStringLiteral("(%1 times in %2 ms)")
                       .arg(w.count)
                       .arg(m_adcOverloadClock.elapsed());
        } else {
            qWarning() << "Hl2Backend: ADC OVERLOAD — reduce LNA gain or attenuate";
        }
        if (w.restartClock) {
            // start(), NOT restart(). restart() reads the elapsed time first,
            // and reading it on a timer that was never started is undefined —
            // which is exactly the first-assertion path, where the clock is
            // invalid by construction. start() is defined on both, and the
            // value restart() returns was discarded anyway. (#5381 review.)
            m_adcOverloadClock.start();
        }
        m_adcOverloadAssertions = 0;
    }
}

double Hl2Backend::wattsToDbm(double watts)
{
    // The meter seam carries dBm (MeterDef unit), and MeterModel converts back
    // to watts for display. Floored at the meter's own low bound so 0 W becomes
    // "nothing" rather than -inf, which would propagate as NaN through the
    // widget's scaling.
    constexpr double kFloorDbm = 0.0;   // 1 mW; matches MeterDef low
    if (!(watts > 0.0))
        return kFloorDbm;
    const double dbm = 10.0 * std::log10(watts * 1000.0);
    return dbm < kFloorDbm ? kFloorDbm : dbm;
}

double Hl2Backend::temperatureCelsius(int raw)
{
    // MOVED, NOT COPIED. The formula is in MetisProtocol.h beside the decode
    // that produces `raw`, because the stream-free poller needs the same
    // conversion and shares no other header with this class. This stays as a
    // forwarder so the existing callers and the tests that pin them keep
    // naming one function rather than a re-typed twin.
    return hl2TemperatureCelsius(raw);
}

void Hl2Backend::applyIoBoardFrequency()
{
    if (!m_metis || m_rx.empty())
        return;

    // The TRANSMIT receiver's frequency — NOT the agree-or-bypass answer the
    // filter board gets. The IO board switches amplifiers, antenna relays and
    // transverters, all of which must follow where the operator will RADIATE.
    // Receive slices parked on other bands are irrelevant to that, and the
    // bypass result (kOcNone) is a relay pattern with no frequency to offer.
    const Receiver* txRx = rx(m_txDdc);
    const double hz = txRx ? txRx->sliceFreqHz : m_rx[0].sliceFreqHz;
    if (!std::isfinite(hz) || hz <= 0.0 || hz > static_cast<double>(0xFF'FF'FF'FF'FFULL)) {
        return;                 // validate before converting to the 40-bit field
    }

    // sliceFreqHz is TRUE-RF and the board's field wants true RF: it compares
    // against band edges to pick a relay. The frequency-calibration scaling in
    // ncoCommandHz() exists to correct the HL2's own reference and belongs only
    // on values going to an NCO register — applying it here would hand the
    // board a slightly wrong frequency for no reason.
    const auto target = static_cast<quint64>(hz + 0.5);

    // The band, from the same bandKeyForHz() table the per-band memory uses, so
    // "which band is this" has exactly one answer in this backend.
    const QString targetBand = bandKeyForHz(hz);
    const bool bandChanged = (targetBand != m_ioBoardBandKey);

    if (!m_ioBoardThrottle) {
        m_ioBoardThrottle = new QTimer(this);
        m_ioBoardThrottle->setSingleShot(true);
        m_ioBoardThrottle->setInterval(kIoBoardThrottleMs);
        connect(m_ioBoardThrottle, &QTimer::timeout, this, [this] {
            const quint64 pending = m_ioBoardSchedule.takePending();
            if (pending == 0) {
                return;                  // cooldown expired with nothing waiting
            }
            if (!sendIoBoardFrequency(pending))
                return;                  // disconnected: nothing to re-arm for
            // Re-arm: a tune still in progress must keep coalescing.
            m_ioBoardThrottle->start();
        });
    }

    // Neither MOX nor TUNE defers the amplifier alone: the TX NCO/filter
    // already follow the requested band. Immediate sends also discard an older
    // coalesced value so the timeout cannot send the board back to that band.
    switch (m_ioBoardSchedule.request(m_connected, m_ioBoardThrottle->isActive(),
                                      bandChanged, target)) {
    case IoBoardAction::DropDisconnected:
    case IoBoardAction::Coalesce:
        return;
    case IoBoardAction::Send:
        break;
    }

    if (!sendIoBoardFrequency(target))
        return;
    m_ioBoardBandKey = targetBand;
    // Restarted rather than left running, so the cooldown is measured from the
    // push that actually went out — a band change mid-sweep resets the window
    // instead of inheriting the remainder of the previous one.
    m_ioBoardThrottle->start();
}

bool Hl2Backend::sendIoBoardFrequency(quint64 hz)
{
    // The only path from either throttle edge to the wire, so the connected
    // guard applies to both. A disconnected tune must not enqueue work for a
    // future session (MetisClient's guard and stop-time purge also enforce it).
    if (!m_connected) {
        m_ioBoardSchedule.reset();
        return false;
    }
    QMetaObject::invokeMethod(m_metis, "setIoBoardTxFrequencyHz",
                              Qt::QueuedConnection, Q_ARG(quint64, hz));
    return true;
}

void Hl2Backend::resetIoBoardSchedule()
{
    // Called on linkDown. A timer left running would make a reconnect coalesce
    // its connect-time frequency as pending instead of pushing it immediately.
    // The band key is cleared so the next session's first push is a band change
    // and takes the leading edge.
    if (m_ioBoardThrottle)
        m_ioBoardThrottle->stop();
    m_ioBoardSchedule.reset();
    m_ioBoardBandKey.clear();
}

// Bandscope block age, negative meaning "never observed" (which
// bandscopeBlockIsCurrent() and bandscopeHeadroom() treat as Absent). The one
// definition for all readers.
std::int64_t Hl2Backend::bandscopeBlockAgeMs() const
{
    return m_bandscopeBlockClock.isValid() ? m_bandscopeBlockClock.elapsed() : -1;
}

void Hl2Backend::resetBandscopeMirrors()
{
    m_bandscopeEnabled = false;
    // The gate does not survive a link edge, so neither does the auto-gain
    // loop's claim on it. Left set, a disarm after the link came back would
    // send a disable for a stream nothing had started.
    m_bandscopeOwnedByAutoGain = false;
    m_ep4Packets = 0;
    m_ep4Drops = 0;
    m_ep4Rewinds = 0;
    m_ep4Blocks = 0;
    m_ep4Timeouts = 0;
    // Back to "never seen", which is what makes the level rows go ABSENT again
    // rather than keep showing the previous session's last reading.
    m_bandscopeBlock = AetherSDR::hl2::Ep4Stats{};
    m_bandscopeBlockClock.invalidate();
    // Any frame request from the previous link is answered by MetisClient's own
    // teardown; dropping the id here only stops a stale one blocking the next
    // caller. It belongs in here rather than at the connect edge alone, for the
    // same reason the counters above do: a link that went down and came back
    // without a start() behind it is still a new link to whoever is asking.
    m_bandscopeFrameRequest = 0;
}

void Hl2Backend::pushAnanTunedFrequencies()
{
    if (!m_metis)
        return;
    for (const auto& ids : m_ids.all()) {
        const Receiver* r = rx(ids.ddcIndex);
        if (!r || ids.ddcIndex < 0)
            continue;
        const auto ddc = static_cast<std::size_t>(ids.ddcIndex);
        if (m_ananTunedPushed.size() <= ddc)
            m_ananTunedPushed.resize(ddc + 1, 0);
        // The slice frequency (the filter's carrier), true RF: the band edges
        // are true RF too, so no frequency calibration here.
        // Build 317: on a transverter band, the IF the filters see.
        const double ifHz = r->sliceFreqHz - xvtrOffsetHz(r->sliceFreqHz);
        const auto hz = static_cast<std::uint32_t>(std::max(0.0, std::round(ifHz)));
        if (hz == m_ananTunedPushed[ddc])
            continue;
        m_ananTunedPushed[ddc] = hz;
        QMetaObject::invokeMethod(m_metis, "setRxTunedHz", Qt::QueuedConnection,
            Q_ARG(int, ids.ddcIndex), Q_ARG(std::uint32_t, hz));
    }
}

void Hl2Backend::applyBandFilter(const char* reason)
{
    ananUnkeyEvent(QStringLiteral("applyBandFilter %1").arg(QLatin1String(reason)));
    if (!m_metis || m_rx.empty())
        return;

    // BEFORE the filter-byte comparison below, deliberately. The relay pattern
    // is unchanged across a move from 7.100 to 7.200 MHz and this function
    // returns early for it, but the IO board still needs the new frequency.
    applyIoBoardFrequency();
    // ANAN port: and the User Out matrix needs the band the receivers are
    // tuned to, however they got there (band button, click, wheel, CAT, TCI).
    pushAnanTunedFrequencies();

    // One filter board, N receivers: the J16 open-collector byte is
    // radio-wide. Agree-or-bypass: if every receiver wants the same filter,
    // engage it; otherwise release all relays (kOcNone) so no receiver is
    // attenuated by another's band choice. Bypass drops the AM-broadcast HPF
    // and can raise the floor near a broadcaster; it is logged below.
    // Keyed or tuning uses the transmit byte (Hl2HardwareOptions::FilterBoard
    // decides which path the relays sit in), and the TX receiver's filter wins
    // when spanned.
    const bool transmitting = m_keyed || m_tuning || m_txTailPending;

    int oc = -1;
    bool spanned = false;
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        const int want = static_cast<int>(
            transmitting ? m_hw.ocTransmitByteForHz(m_rx[i].sliceFreqHz - xvtrOffsetHz(m_rx[i].sliceFreqHz))
                         : m_hw.ocReceiveByteForHz(m_rx[i].sliceFreqHz - xvtrOffsetHz(m_rx[i].sliceFreqHz)));   // build 317: IF
        if (oc < 0)
            oc = want;
        else if (want != oc)
            spanned = true;
    }
    if (oc < 0)
        return;

    // Build 387 (operator, 14.11: "on a conflict of the filters the FTX
    // receiver keeps its filter; the second receiver works as it is, the
    // operator can move it to the other ADC"): with FTX on, the receive
    // filter is the FTX receiver's, not the bypass.
    if (spanned && !transmitting && m_ftxDdc >= 0) {
        if (const Receiver* fr = rx(m_ftxDdc)) {
            oc = static_cast<int>(m_hw.ocReceiveByteForHz(fr->sliceFreqHz - xvtrOffsetHz(fr->sliceFreqHz)));
            spanned = false;
        }
    }
    if (spanned) {
        // While KEYED the transmit receiver's filter wins outright. Radiating
        // through a bypassed filter bank because a second receiver happened to
        // be parked on another band would put harmonics on the air, and no
        // receive-side convenience justifies that.
        if (transmitting) {
            const Receiver* txRx = rx(m_txDdc);
            oc = txRx ? static_cast<int>(m_hw.ocTransmitByteForHz(txRx->sliceFreqHz - xvtrOffsetHz(txRx->sliceFreqHz)))
                      : static_cast<int>(kOcNone);
        } else {
            oc = static_cast<int>(kOcNone);
        }
    }

    if (oc == m_ocFilterByte)
        return;
    const int previous = m_ocFilterByte;
    m_ocFilterByte = oc;

    // INFO, not debug. There is no readback: the gateware forwards this byte to
    // the filter board over I2C and nothing comes back, so this log line is the
    // ONLY evidence of what the relays were told to do. A support log captured
    // after the fact has to already contain it. (aether.hl2)
    //
    // The spanned case names itself, because "why did my noise floor rise when I
    // opened a second receiver" is otherwise an unanswerable support question.
    QString forWhat;
    if (spanned) {
        QStringList mhz;
        for (const Receiver& r : m_rx)
            mhz << QString::number(r.sliceFreqHz / 1.0e6, 'f', 3);
        forWhat = QStringLiteral("receivers spanning bands (%1 MHz)%2")
                      .arg(mhz.join(QStringLiteral(", ")),
                           (m_keyed || m_tuning)
                               ? QStringLiteral(" — TX receiver's filter forced")
                               : QStringLiteral(" — BYPASSED, AM-broadcast HPF is out"));
    } else {
        forWhat = QStringLiteral("%1 MHz")
                      .arg(QString::number(m_rx[0].sliceFreqHz / 1.0e6, 'f', 6));
    }

    qCInfo(lcHl2).nospace()
        << "HL2 band filter: " << QString::asprintf("0x%02X", oc)
        << " (" << ocFilterName(static_cast<std::uint8_t>(oc)) << ") for "
        << forWhat
        << " — was "
        << (previous < 0 || previous > 0x7F
                ? QStringLiteral("unset")
                : QString::asprintf("0x%02X", previous))
        << ", trigger=" << reason;

    QMetaObject::invokeMethod(m_metis, "setBandFilter", Qt::QueuedConnection,
        Q_ARG(int, oc));
}

void Hl2Backend::emitSliceState(int ddc)
{
    Receiver* r = rx(ddc);
    const auto* ids = m_ids.byDdc(ddc);
    if (!r || !ids)
        return;

    SliceDelta d;
    d.panId = ids->panId;
    // Publish only modes this radio demodulates: modeFromString() falls back
    // to USB, so an unsupported mode would play USB while reading back as
    // chosen. publishedModeStrings() is a subset of knownModeStrings(), so the
    // menu never offers a mode the restore boundary rejects.
    d.modeList = publishedModeStrings();
    d.frequency = r->sliceFreqHz / 1.0e6;   // MHz
    d.mode = r->mode;
    d.filterLow = r->filterLowHz;
    d.filterHigh = r->filterHighHz;
    d.audioGain = qRound(r->audioGain * 100.0f);
    d.audioMute = r->audioMuted;
    d.audioPan = r->audioPanPercent;
    // A restored blanker, once, so the NB control shows it. Not on every echo:
    // SliceModel re-emits all three NB signals for each one it receives.
    if (r->nbEchoPending) {
        d.nbKind = r->nbKind;
        d.nbLevel = r->nbLevel;
        d.nbFill = r->nbFill;
        r->nbEchoPending = false;
    }
    // The AGC pair the DSP is running, so a restored AGC is visible (#4909).
    // Safe to echo: SliceModel::applyDelta() assigns these without emitting
    // agcCommandIssued.
    d.agcMode = r->agcMode;
    d.agcThreshold = r->agcThresholdDb;
    // The AGC-off level and APF the receiver holds; applyChanges() guards
    // each, so an echo at an unchanged value emits nothing.
    d.agcOffLevel = r->agcOffLevel;
    d.apf = r->apfOn;
    d.apfLevel = r->apfLevel;
    d.anf = r->anfOn;
    d.anfLevel = r->anfLevel;
    // The squelch pair the receiver holds and has pushed to its chain, so the
    // SQL control shows the receiver's state. Safe to echo:
    // SliceModel::applyChanges() does not emit squelchCommandIssued.
    d.squelchOn = r->squelchOn;
    d.squelchLevel = r->squelchLevel;
    // The RIT/XIT the receiver holds, so the readout shows what it applies (a
    // clamped offset, or a fresh connect at zero). applyChanges() emits only
    // ritChanged/xitChanged, never the command signals, so this cannot loop.
    d.ritOn = r->ritOn;
    d.ritFreq = r->ritHz;
    d.xitOn = r->xitOn;
    d.xitFreq = r->xitHz;
    // Exactly one slice is the TX slice (the one on m_txDdc). Unset, txSlice()
    // is null and RadioModel's interlock refuses every key; set on all, the
    // operator could key from a receiver the TX NCO is not following.
    d.txSlice = (ddc == m_txDdc)
                && !(splitOfOwner(ids->uiNumber) && splitOfOwner(ids->uiNumber)->tx);   // build 470
    // Exactly one slice is active, so consumers (e.g. the RX Controls applet)
    // resolve the receiver the operator is working on.
    d.active = (ddc == m_activeDdc)
               && !(splitOfOwner(ids->uiNumber) && splitOfOwner(ids->uiNumber)->active);   // build 496
    // Build 248 (operator, 10.11: the flag's antenna buttons did not follow
    // the ANT panel): the antennas as the ANT panel holds them.
    // Build 865 (operator, 28.11: "on ADC2 the flag shows RX2 instead of ANT1,
    // and RX2 is in the antenna list and can be chosen; there should only be
    // the antennas"): a receiver on ADC2 shows the same ANT1-3 choice --
    // "RX2" was not an antenna, only the name of the ADC2 input.
    {
        const QStringList ants{QStringLiteral("ANT1"), QStringLiteral("ANT2"), QStringLiteral("ANT3")};
        const auto& st = AppSettings::instance();
        const int rxAnt = std::clamp(st.value(QStringLiteral("AnanRxAnt"), 0).toInt(), 0, 2);
        const int txAnt = std::clamp(st.value(QStringLiteral("AnanTxAnt"), 0).toInt(), 0, 2);
        d.rxAntennaList = ants;
        d.rxAntenna = ants[rxAnt];
        d.txAntennaList = ants;
        d.txAntenna = ants[txAnt];
    }
    emit sliceChanged(ids->uiNumber, d);
    // Build 470: the SPLIT VFO clones its owner -- republished with it, and its
    // demodulator re-shifted for the owner's NCO, RIT and mode now.
    if (splitOfOwner(ids->uiNumber)) {
        pushSplitShift(ids->uiNumber);
        emitSplitSliceState(ids->uiNumber);
    }
}

void Hl2Backend::splitOn(int ownerUi, double hz)
{
    const int ddc = ddcForSlice(ownerUi);
    Receiver* r = rx(ddc);
    if (ownerUi < 0 || ownerUi >= kSplitOwners) {
        qCWarning(lcHl2) << "ANAN: SPLIT refused: only receivers 1 and 2 have a second VFO";
        return;
    }
    if (!r || !r->dsp || !(hz > 0.0) || m_ids.byUi(splitUiOf(ownerUi))) {
        qCWarning(lcHl2) << "ANAN: SPLIT refused (receiver" << ownerUi << "not running)";
        return;
    }
    SplitVfo& sp = m_splits[static_cast<std::size_t>(ownerUi)];
    const bool was = sp.on;
    sp.on = true;
    sp.freqHz = hz;
    if (!was) {
        sp.sMeter.reset();
        sp.panPercent = kAudioPanCentre;
        sp.gain = r->audioGain;   // build 486: starts at its receiver's volume
        sp.agcThresholdDb = r->agcThresholdDb;   // build 489: and at its AGC-T
        sp.agcTopSent = std::numeric_limits<double>::quiet_NaN();
        defineSliceLevelMeter(splitUiOf(ownerUi));   // build 472: its S-meter
    }
    qCInfo(lcHl2) << "ANAN: SPLIT on receiver" << ddc + 1 << "at" << hz << "Hz";
    const double shift = dspShiftHz(hz, r->ncoHz) - cwBfoHz(r->mode);
    QMetaObject::invokeMethod(r->dsp, "setSubReceiver", Qt::QueuedConnection,
                              Q_ARG(bool, true), Q_ARG(double, shift));
    pushSplitBalance(ownerUi);   // build 513: the sub receiver into the mixers, with its own fader and balance
    if (!was) {
        // A split transmits on its second VFO.
        if (m_txDdc != ddc)
            setTxSlice(ownerUi);
        for (SplitVfo& o : m_splits)
            o.tx = false;
        sp.tx = true;
        setTxFrequency(hz);
    }
    emitSliceState(ddc);
}

void Hl2Backend::splitOff(int ownerUi, const char* why)
{
    if (ownerUi < 0) {
        for (int o = 0; o < kSplitOwners; ++o)
            splitOff(o, why);
        return;
    }
    SplitVfo* sp = splitOfOwner(ownerUi);
    if (!sp)
        return;
    const int ddc = ddcForSlice(ownerUi);
    Receiver* r = rx(ddc);
    const bool wasTx = sp->tx;
    qCInfo(lcHl2) << "ANAN: SPLIT off, receiver" << ownerUi + 1 << "(" << why << ")";
    *sp = {};
    if (r && r->dsp)
        QMetaObject::invokeMethod(r->dsp, "setSubReceiver", Qt::QueuedConnection,
                                  Q_ARG(bool, false), Q_ARG(double, 0.0));
    emit sliceRemoved(splitUiOf(ownerUi));
    withdrawSliceLevelMeter(splitUiOf(ownerUi));   // build 472
    m_mixPendingSub[static_cast<std::size_t>(ownerUi)].clear();
    pushSplitBalance(ownerUi);   // build 513: the sub receiver out of the mixers
    if (r) {
        if (wasTx && ddc == m_txDdc)
            setTxFrequency(r->sliceFreqHz);
        emitSliceState(ddc);
    }
}

void Hl2Backend::pushSplitBalance(int ownerUi)
{
    // Build 513: the sub receiver is a contributor of its own in every mixer
    // (its fader and balance there, beside its receiver's); nothing of the
    // pair is mixed in the receiver's chain any more.
    Q_UNUSED(ownerUi);
    pushAudioMix();
    ananPushCodecMix();
}

void Hl2Backend::pushSplitShift(int ownerUi)
{
    const SplitVfo* sp = splitOfOwner(ownerUi);
    const Receiver* r = rx(ddcForSlice(ownerUi));
    if (!sp || !r || !r->dsp)
        return;
    QMetaObject::invokeMethod(r->dsp, "setSubShift", Qt::QueuedConnection,
                              Q_ARG(double, dspShiftHz(sp->freqHz, r->ncoHz) - cwBfoHz(r->mode)));
}

void Hl2Backend::emitSplitSliceState(int ownerUi)
{
    const SplitVfo* sp = splitOfOwner(ownerUi);
    const int ddc = ddcForSlice(ownerUi);
    const Receiver* r = rx(ddc);
    const auto* ids = m_ids.byDdc(ddc);
    if (!sp || !r || !ids)
        return;
    SliceDelta d;
    d.panId = ids->panId;
    // Build 476: named after its receiver -- A' / B' (U+2032), everywhere
    // the slice letter is shown (SliceLabel).
    d.letter = QString(QChar(u'A' + ownerUi)) + QChar(0x2032);
    d.modeList = publishedModeStrings();
    d.frequency = sp->freqHz / 1.0e6;
    d.mode = r->mode;
    d.filterLow = r->filterLowHz;
    d.filterHigh = r->filterHighHz;
    d.audioGain = qRound(sp->gain * 100.0f);   // build 486: its own volume
    d.audioMute = r->audioMuted;
    d.audioPan = sp->panPercent;   // build 471: its own balance
    d.agcMode = r->agcMode;
    d.agcThreshold = sp->agcThresholdDb;   // build 489: its own
    d.txSlice = sp->tx && ddc == m_txDdc;
    d.active = sp->active && ddc == m_activeDdc;   // build 496
    // ANAN fork build 805 (operator, 26.11): transmitting on the sub receiver
    // puts the TX at its frequency + the owner's XIT (setTxFrequency), so the
    // sub receiver shows that XIT (its dashed line on the panadapter, the TX
    // waterfall / TX zoom position); off TX it shows none.
    const bool subTx = sp->tx && ddc == m_txDdc;
    d.xitOn = subTx && r->xitOn;
    d.xitFreq = subTx ? r->xitHz : 0;
    emit sliceChanged(splitUiOf(ownerUi), d);
}

int Hl2Backend::ananAntennaIndex(const QString& token)
{
    // "ANT1".."ANT3" -> 0..2; anything else (RX2, a Flex name) -> -1.
    const QString t = token.trimmed().toUpper();
    if (t.size() == 4 && t.startsWith(QLatin1String("ANT")) && t[3] >= QLatin1Char('1')
        && t[3] <= QLatin1Char('3'))
        return t[3].unicode() - '1';
    return -1;
}

void Hl2Backend::setAnanAntennaSetting(const QString& key, int index)
{
    // The ANT panel's setting; the 300 ms tick pushes it to the radio and
    // republishes the slices (the panel follows its slice's antenna echo).
    auto& st = AppSettings::instance();
    if (st.value(key, 0).toInt() == index)
        return;
    st.setValue(key, index);
    st.save();
}

ReceiveDispatch Hl2Backend::requestSliceRxAntenna(int sliceId, const QString& antenna)
{
    // Build 248: the VFO flag's RX antenna = the ANT panel's ADC1 antenna.
    const int ddc = ddcForSlice(sliceId);
    if (!rx(ddc))
        return ReceiveDispatch::Unsupported;
    const int a = ananAntennaIndex(antenna);
    if (a < 0 || (ddc < 2 && m_ananAdc[ddc] == 1)) {
        emitSliceState(ddc);   // RX2 input: nothing to choose; put the label back
        return ReceiveDispatch::Dispatched;
    }
    setAnanAntennaSetting(QStringLiteral("AnanRxAnt"), a);
    return ReceiveDispatch::Dispatched;
}

// Build 222: TCI I/Q of one receiver, on the I/O thread. The DDC stream is
// centred on the NCO; TCI's dds: is the pan centre (NCO + view offset), so
// the samples are mixed down by the view offset, then converted to the rate
// TCI asked for (P1PsResampler, power-of-two ratios) and sent in frames of
// 1024 I/Q pairs.
void Hl2Backend::attachDrm(Receiver& r)
{
    if (!r.dsp)
        return;
    QMetaObject::invokeMethod(r.dsp, [dsp = r.dsp, eng = r.drm] {
        dsp->setDrmEngine(eng);
    }, Qt::QueuedConnection);
}

void Hl2Backend::drmCommand(const QVariantMap& m)
{
    // ANAN port (DrmApplet): the DRM decoder on one slice's receiver. The slice
    // is put in DRM mode by the GUI first: WDSP then runs no demodulator, the
    // DRM filter (+-5 kHz by default, on the panadapter) selects the station,
    // and the chain's output is that filtered I/Q at the audio rate.
    const int sliceId = m.value(QStringLiteral("slice")).toInt();
    const QString action = m.value(QStringLiteral("action")).toString();
    const int ddc = ddcForSlice(sliceId);
    Receiver* r = rx(ddc);
    if (!r) {
        qCWarning(lcHl2) << "ANAN: DRM" << action << "for slice" << sliceId << "-- no such receiver";
        return;
    }
    if (action == QLatin1String("start")) {
        if (!r->drm) {
            r->drm = std::make_shared<aether_drm::DrmEngine>();
            r->drmSlideSeen = 0;
            r->drmJournalinePage = 0;
        }
        aether_drm::Settings st;
        const QVariantMap sm = m.value(QStringLiteral("settings")).toMap();
        st.freqInterpolation = sm.value(QStringLiteral("freqInt"), 1).toInt();
        st.timeInterpolation = sm.value(QStringLiteral("timeInt"), 1).toInt();
        st.mlcIterations = sm.value(QStringLiteral("mlcIter"), 1).toInt();
        st.flipSpectrum = sm.value(QStringLiteral("flip"), false).toBool();
        r->drm->setSettings(st);
        r->drm->start(24000);   // the chain's audio rate (AudioEngine's native RX rate)
        attachDrm(*r);
        if (!m_drmTimer) {
            m_drmTimer = new QTimer(this);
            m_drmTimer->setInterval(250);
            connect(m_drmTimer, &QTimer::timeout, this, &Hl2Backend::publishDrm);
        }
        m_drmTimer->start();
        qCInfo(lcHl2) << "ANAN: DRM decoder on for receiver" << ddc + 1 << "(slice" << sliceId << ")"
                      << (aether_drm::DrmEngine::fdkAacAvailable() ? "-- FDK-AAC found"
                                                                    : "-- no FDK-AAC library: no audio");
        return;
    }
    if (!r->drm)
        return;
    if (action == QLatin1String("stop")) {
        // Detach on the I/O thread, then stop there: the dsp may be inside
        // pushIq() right now.
        auto eng = std::move(r->drm);
        r->drm.reset();
        if (r->dsp) {
            QMetaObject::invokeMethod(r->dsp, [dsp = r->dsp, eng] {
                dsp->setDrmEngine(nullptr);
                eng->stop();
            }, Qt::QueuedConnection);
        } else {
            eng->stop();
        }
        QVariantMap off;
        off.insert(QStringLiteral("running"), false);
        emit drmStatusReady(sliceId, off);
        qCInfo(lcHl2) << "ANAN: DRM decoder off for receiver" << ddc + 1;
        return;
    }
    if (action == QLatin1String("service")) {
        r->drm->selectService(m.value(QStringLiteral("index")).toInt());
        return;
    }
    if (action == QLatin1String("journaline")) {
        r->drmJournalinePage = std::max(0, m.value(QStringLiteral("page")).toInt());
        r->drm->requestJournalinePage(r->drmJournalinePage);
        return;
    }
    if (action == QLatin1String("settings")) {
        aether_drm::Settings st;
        st.freqInterpolation = m.value(QStringLiteral("freqInt"), 1).toInt();
        st.timeInterpolation = m.value(QStringLiteral("timeInt"), 1).toInt();
        st.mlcIterations = m.value(QStringLiteral("mlcIter"), 1).toInt();
        st.flipSpectrum = m.value(QStringLiteral("flip"), false).toBool();
        r->drm->setSettings(st);
        return;
    }
}

void Hl2Backend::publishDrm()
{
    bool any = false;
    for (const auto& ids : m_ids.all()) {
        Receiver* r = rx(ids.ddcIndex);
        if (!r || !r->drm)
            continue;
        any = true;
        const aether_drm::Status st = r->drm->status();
        const auto light = [](aether_drm::Light l) { return static_cast<int>(l); };
        QVariantMap m;
        m.insert(QStringLiteral("running"), st.running);
        m.insert(QStringLiteral("fdk"), st.fdkAvailable);
        m.insert(QStringLiteral("lights"), QVariantList{light(st.io), light(st.timeSync),
            light(st.freqSync), light(st.fac), light(st.sdc), light(st.msc)});
        m.insert(QStringLiteral("synced"), st.synced);
        m.insert(QStringLiteral("snr"), st.snrDb);
        m.insert(QStringLiteral("offsetHz"), st.freqOffsetHz);
        m.insert(QStringLiteral("robustness"), st.robustness ? QString(QChar(st.robustness)) : QString());
        m.insert(QStringLiteral("bandwidthKHz"), st.bandwidthKHz);
        m.insert(QStringLiteral("interleaver"), QString::fromStdString(st.interleaver));
        m.insert(QStringLiteral("mscQam"), QString::fromStdString(st.mscQam));
        m.insert(QStringLiteral("sdcQam"), QString::fromStdString(st.sdcQam));
        QVariantList services;
        for (const auto& sv : st.services) {
            QVariantMap o;
            o.insert(QStringLiteral("present"), sv.present);
            o.insert(QStringLiteral("audio"), sv.audio);
            o.insert(QStringLiteral("id"), static_cast<quint32>(sv.id));
            o.insert(QStringLiteral("label"), QString::fromStdString(sv.label).trimmed());
            o.insert(QStringLiteral("codec"), QString::fromStdString(sv.codec));
            o.insert(QStringLiteral("kbps"), sv.bitrateKbps);
            o.insert(QStringLiteral("language"), QString::fromStdString(sv.language));
            o.insert(QStringLiteral("country"), QString::fromStdString(sv.country).toUpper());
            o.insert(QStringLiteral("decodable"), sv.decodable);
            services << o;
        }
        m.insert(QStringLiteral("services"), services);
        m.insert(QStringLiteral("audioService"), st.audioService);
        m.insert(QStringLiteral("dataService"), st.dataService);
        m.insert(QStringLiteral("text"), QString::fromStdString(st.textMessage).trimmed());
        m.insert(QStringLiteral("time"), QString::fromStdString(st.utcTime));
        QStringList jl;
        for (const auto& l : st.journaline)
            jl << QString::fromStdString(l);
        m.insert(QStringLiteral("journaline"), jl);
        m.insert(QStringLiteral("journalinePage"), st.journalinePage);
        m.insert(QStringLiteral("inputDbfs"), st.inputLevelDbfs);
        emit drmStatusReady(ids.uiNumber, m);

        aether_drm::Slide slide;
        if (r->drm->latestSlide(r->drmSlideSeen, slide)) {
            r->drmSlideSeen = slide.serial;
            emit drmSlideReady(ids.uiNumber,
                QByteArray(reinterpret_cast<const char*>(slide.data.data()),
                           static_cast<qsizetype>(slide.data.size())),
                QString::fromStdString(slide.name));
        }
    }
    if (!any && m_drmTimer)
        m_drmTimer->stop();
}

void Hl2Backend::tciIqTap(std::size_t ddc, const std::vector<std::complex<float>>& iq)
{
    TciIqTap& t = m_tciTaps[ddc];
    const int inRate = m_tciIqInRateHz.load(std::memory_order_relaxed);
    if (inRate <= 0 || t.outRate <= 0 || iq.empty())
        return;
    if (t.rs.inRateHz() != inRate || t.rs.outRateHz() != t.outRate) {
        const int hi = std::max(inRate, t.outRate), lo = std::min(inRate, t.outRate);
        if (lo <= 0 || hi % lo != 0 || ((hi / lo) & (hi / lo - 1)) != 0)
            return;   // not a power-of-two ratio: nothing sensible to send
        t.rs.configure(inRate, t.outRate);
        t.pending.clear();
    }
    // Build 266: the HPSDR wire puts a signal ABOVE the NCO at NEGATIVE
    // frequency (Hl2RxDsp::processIqBlock: the demodulator takes the raw wire,
    // the spectrum its conjugate). A TCI I/Q stream is centred on the reported
    // dds with the spectrum upright -- what Thetis does with "Swap IQ" (on by
    // default, it negates Q). Build 222 sent the raw wire: every skimmer saw
    // the band mirrored about the centre, and with a dragged pan view it also
    // shifted the wrong way. Conjugate first, then move the view centre
    // (NCO + viewOffsetHz = the dds TCI reports) to 0 Hz. (Build 939: the
    // offset is 0 now -- dds is the DDC since build 912; see emitPanState.)
    const double offset = m_tciIqOffsetHz[ddc].load(std::memory_order_relaxed);
    std::vector<std::complex<float>>& upright = t.upright;
    upright.resize(iq.size());
    if (offset != 0.0) {
        constexpr double kTwoPi = 6.283185307179586;
        const double step = -kTwoPi * offset / inRate;
        for (std::size_t k = 0; k < iq.size(); ++k) {
            upright[k] = std::conj(iq[k]) * std::complex<float>(static_cast<float>(std::cos(t.phase)),
                                                                static_cast<float>(std::sin(t.phase)));
            t.phase += step;
        }
        t.phase = std::remainder(t.phase, kTwoPi);
    } else {
        for (std::size_t k = 0; k < iq.size(); ++k)
            upright[k] = std::conj(iq[k]);
    }
    t.out.clear();
    t.rs.process(upright.data(), static_cast<int>(upright.size()), t.out);
    for (double v : t.out) {
        const float f = static_cast<float>(v);
        t.pending.append(reinterpret_cast<const char*>(&f), sizeof f);
    }
    // Build 322 (operator, 12.11: TciCwSkimmer gets ~95 frames/s of I/Q at
    // the right rate -- build 321's counters -- yet restarts the stream after
    // 5 s and drops the connection after 6). The TCI specification declares
    // the stream frame as a fixed struct, `float data[4096]` after the 64-byte
    // header: 2048 I/Q pairs, 16448 bytes, which is what ExpertSDR3 sends and
    // what upstream AetherSDR's HL2 tap cuts (2048 pairs). Build 222 sent 1024
    // pairs (8256 bytes); a client that takes the frame as that struct, or
    // checks its size, rejects every one. 2048 pairs: 43 ms at 48 kHz.
    constexpr int kFrameBytes = 2048 * 2 * static_cast<int>(sizeof(float));
    while (t.pending.size() >= kFrameBytes) {
        emit tciIqReady(t.channel, t.pending.left(kFrameBytes), t.outRate);
        t.pending.remove(0, kFrameBytes);
    }
}

void Hl2Backend::emitPanState(int ddc)
{
    const Receiver* r = rx(ddc);
    const auto* ids = m_ids.byDdc(ddc);
    if (!r || !ids)
        return;
    // ANAN fork build 939 (operator, 1.12, a user's log: "our TCI problem is
    // still there and it is tied to the zoom"). OUR ERROR, left by build 912:
    // dds: became the DDC (NCO) frequency there, but the I/Q tap still moved
    // the VIEW centre (NCO + viewOffsetHz, build 266's dds) to 0 Hz. Zoomed or
    // dragged, the view centre is off the DDC by viewOffsetHz, so the client
    // drew every signal that many Hz off -- and the offset changes with every
    // zoom step around the mouse and every drag inside the captured band,
    // with the DDC (and dds) standing still. The stream is now centred on the
    // DDC, the dds it is reported with: no shift (only the conjugation).
    if (ddc >= 0 && ddc < static_cast<int>(kTciIqTaps))
        m_tciIqOffsetHz[static_cast<std::size_t>(ddc)].store(0.0, std::memory_order_relaxed);
    m_tciIqInRateHz.store(m_sampleRateHz, std::memory_order_relaxed);
    // The pan centre is the NCO, NOT the slice. This is the whole point of the
    // decoupling: the display describes where the receiver's window is, and the
    // slice moves inside it.
    //
    // The SPAN is radio-wide (0x00[25:24] is one field), so every pan reports
    // the same bandwidth and a different centre.
    // ANAN-100D port: the bandwidth is the zoomed view (panViewHz); the rate
    // itself goes to the rate label through AnanUiState.
    anan::AnanUiState::instance().sampleRateHz = m_sampleRateHz;
    // MicronSDR branch, build 925: the band scope follows the view.
    if (m_micron.load(std::memory_order_relaxed) && ddc == 0) {
        // Build 928 (operator, 30.11: "the width does not widen"): the
        // panadapter widget holds a zoom inside AnanUiState's rate (the ANAN's
        // DDC rate) -- with the band scope's own width there it could never
        // grow past it. The Micron's ceiling is the widest band scope; the
        // band scope itself follows the view (micronFitScope).
        anan::AnanUiState::instance().sampleRateHz = micron::MicronUsb::bs0SpanHz(micron::MicronUsb::BS0_RATES - 1);
        pushMicronScope(*r);
    }
    // (build 930: the picture for the new view goes out below, after the
    // geometry, so the widget draws it in that view at once.)
    // Build 209: the VIEW centre, which may sit off the NCO (viewOffsetHz).
    emit panCenterBandwidthChanged(ids->panId, panCenterHz(*r) / 1.0e6,
                                   panViewHz(*r) / 1.0e6);
    // MicronSDR branch, build 930: a zoom step or a drag composes the picture
    // of the new view from what is there, at once (Panarama: every redraw).
    if (m_micron.load(std::memory_order_relaxed) && ddc == 0)
        micronPublishView(false);
}

void Hl2Backend::emitAllSliceState()
{
    for (const auto& ids : m_ids.all())
        emitSliceState(ids.ddcIndex);
}

void Hl2Backend::emitAllPanState()
{
    for (const auto& ids : m_ids.all())
        emitPanState(ids.ddcIndex);
}

}  // namespace AetherSDR::hl2
