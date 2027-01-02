#pragma once

#include "core/backends/AutoRfGainControl.h"
#include "core/backends/IRadioBackend.h"
#include "core/CwxLocalKeyer.h"
#include "core/dsp/WdspChannel.h"
#include "core/dsp/WdspSMeter.h"

#include <QElapsedTimer>
#include <QHash>   // build 1004
#include <QJsonObject>
#include <QPointer>
#include <QString>
#include <QThread>
#include <QTimer>
#include <QVariantMap>

#include "core/backends/hl2/Hl2AdcPairing.h"
#include "core/backends/hl2/Hl2AutoGainPolicy.h"
#include "core/backends/hl2/Hl2BandMemoryPolicy.h"
#include "core/backends/hl2/Hl2CapabilityAnnouncer.h"
#include "core/backends/hl2/Hl2DbReference.h"
#include "core/backends/hl2/Hl2HardwareOptions.h"
#include "core/backends/hl2/Hl2IoBoardPolicy.h"
#include "core/backends/hl2/Hl2TelemetryCadence.h"  // Hl2LinkState (#15)
#include "core/backends/hl2/Hl2TelemetryService.h"  // borrowed, owned by RadioModel
#include "core/backends/hl2/Hl2TelemetrySource.h"   // the shared attribution rule
#include "core/backends/hl2/Hl2RateCommit.h"
#include "core/backends/hl2/Hl2Receivers.h"
#include "core/backends/hl2/MetisProtocol.h"   // Hl2Telemetry
#include "core/backends/anan/AnanTxMonitor.h"
#include "core/backends/anan/P2Protocol.h"   // AnanModel / ModelTraits
#include "core/backends/anan/P1Protocol.h"   // P1PsResampler (TCI IQ, build 222)

#include <QByteArray>

#include <span>
#include <atomic>
#include <cstdint>
#include <algorithm>
#include <deque>
#include <array>
#include <mutex>
#include <limits>
#include <memory>
#include <utility>
#include <optional>
#include <vector>

namespace AetherSDR::fdv {
class FdvEngine;
class HalfbandResampler;
}

namespace aether_drm { class DrmEngine; }

namespace AetherSDR { class ClientComp; }
namespace AetherSDR::anan { class AnanPureSignal; class AnanTxEngine; struct Xvtr; }

namespace AetherSDR::hl2 {

class MetisClient;
class Hl2RxDsp;
class Hl2AudioMixer;
class Hl2TxDsp;

// The IQ rates the HL2's DDC can run, ascending. One list serves as the
// capability advertisement (sampleRatesHz), the pan zoom limits and the snap set
// (nearestIqSampleRateHz), because on this radio the pan span IS the sample rate
// (Hl2Backend::emitPanState). In the header so the capability test asserts
// against this array, not a copy.
inline constexpr int kIqSampleRatesHz[] = {48000, 96000, 192000, 384000};
// ANAN-100D port: Protocol 2 DDC rates (one DDC per receiver, no shared link
// encoding), up to 1536 kHz.
inline constexpr int kAnanIqSampleRatesHz[] = {48000, 96000, 192000, 384000, 768000, 1536000};

// The wideband converter view this backend declares when connected. A free
// function so a typo in the named extension verb is caught by a socket-free test.
[[nodiscard]] AetherSDR::WidebandConverterView widebandConverterViewRecord() noexcept;

// IRadioBackend for the Hermes-Lite 2 (HPSDR Protocol 1, raw IQ). Owns a
// MetisClient (UDP wire) and the Hl2RxDsp/Hl2TxDsp chains (RFC §5.5).
// THIS BACKEND CAN KEY THE RADIO. capabilities().canTransmit reports TX
// availability; automation defers to the bridge's TX gate and MetisClient
// refuses independently at the wire, so neither gate is the only one.
// Wire and DSP run on a dedicated I/O thread; this backend paces EP2, and the
// gateware watchdog halts the stream if EP2 stops. IAutoRfGainControl methods
// are thin forwarders to this class's own names.
class Hl2Backend : public IRadioBackend, public IAutoRfGainControl {
    Q_OBJECT

public:
    // Build 373: the object whose speakerFrameReady() carries the loudspeaker
    // audio (emitted on the audio thread); MainWindow connects it straight to
    // the AudioEngine. Never null after construction.
    [[nodiscard]] Hl2AudioMixer* audioMixer() const noexcept { return m_audioMixer; }
    // False when the operator switched the audio thread off (AppSettings
    // "AnanAudioThread" = False, read once at start): the mix then runs on the
    // backend's thread as before build 373 -- a way back without a rebuild.
    [[nodiscard]] bool audioThreadActive() const noexcept { return m_audioThreadActive; }
    // Build 374: the computer's transmit audio (microphone, DAX, TCI) without
    // the GUI thread. MainWindow connects AudioEngine::txTransportPcmReady to
    // this with audioMixer() as the context object, so it runs on the
    // "anan-audio" thread; from there the block is queued to the modulator's
    // thread. Does what RadioModel::submitTxAudio() does (the dispatch fence)
    // and then submitTxAudio(), which reads only atomics. Thread-safe.
    void submitTxAudioDirect(const QByteArray& int16Stereo, int sampleRateHz, TxAudioSource source,
                             const TxCoordinator::Context& context);

    // ANAN-100D port: the Protocol 2 transport (radio I/O thread), for the
    // Wideband Monitor's widebandFrame signal and setWideband().
    QObject* ananTransport() const;
    // ANAN-100D port: the PureSignal controller (GUI thread).
    anan::AnanPureSignal* pureSignal() const;
    // ANAN-100D port: this backend now drives only the ANAN over openHPSDR
    // Protocol 2 (anan::P2Transport); Hermes-Lite 2 support was removed. The
    // class keeps its historical name (see the port journal, stage H2).
    explicit Hl2Backend(QObject* parent = nullptr);
    ~Hl2Backend() override;

    RadioCapabilities capabilities() const override;
    // Build 302: what a not-yet-connected openHPSDR backend declares, with no
    // backend at all (RadioModel serves it while nothing is connected).
    [[nodiscard]] static RadioCapabilities presumedCapabilities();
    // Demodulates in-process (Hl2RxDsp); there is no VITA-49 stream at all.
    bool ownsRxAudio() const override { return true; }

    void connectRadio(const RadioConnectRequest& request) override;
    // RFC #4603: the client is this radio's memory. Restored state is validated and
    // stashed here pre-connect, applied during connect/pushInitialState; capture
    // reports through currentOperatingState() + operatingStateChanged().
    void applyRestoredState(const RestoredRadioState& state) override;
    // The validated document applyRestoredState() kept (test seam).
    // currentOperatingState() reads the receivers, seeded only at linkUp, so
    // pre-connect tests assert here instead (#5031).
    const RestoredRadioState& restoredStateForTest() const { return m_restoredState; }
    RestoredRadioState currentOperatingState() const override;
    void disconnectRadio() override;
    bool isConnected() const override;

    void setSliceFrequency(int sliceId, double hz) override;
    // `requested`: alias spellings (CWU/NFM/WFM) are canonicalised onto
    // publishedModeStrings() before a slice holds them.
    void setSliceMode(int sliceId, const QString& requested) override;
    void setSliceFilter(int sliceId, int lowHz, int highHz) override;
    // ANAN fork build 1004 (operator, 06.12: "AeRX profiles keep all the
    // filter widths of all the receivers for all the modes; on activation
    // apply them, on deactivation the normal per-mode memory"). Each receiver
    // keeps the passband last used in each mode and takes it back on a
    // return to that mode (setSliceMode; before 1004 a mode change always
    // set the mode's default). AppSettings "AnanRxModeFilters" =
    // {"<receiver>": {"<MODE>": [low, high], ...}, ...}.
    // The whole memory, the open receivers' current passbands included.
    [[nodiscard]] QJsonObject modeFilterMemory();
    // Replace the memory and give every open receiver the passband it holds
    // for the receiver's current mode.
    void applyModeFilterMemory(const QJsonObject& memory);
    void setCwPitch(int hz) override;
    void setSliceAgc(int sliceId, const QString& mode, int thresholdDb) override;
    // Impulse noise blankers, run in host WDSP (the HL2 has no firmware DSP); at
    // most one of the two runs. NR and ANF are deliberately not implemented and
    // stay hidden.
    void setSliceNoiseBlanker(int sliceId, AetherSDR::NoiseBlankerKind kind,
                              int level, AetherSDR::NoiseBlankerFill fill) override;
    ReceiveDispatch requestSliceDsp(int sliceId, const SliceDspRequest& request) override;
    ReceiveDispatch requestSliceControl(int sliceId, const SliceControlRequest& request) override;
    // Build 248: the VFO flag's RX antenna (the ANT panel's AnanRxAnt).
    ReceiveDispatch requestSliceRxAntenna(int sliceId, const QString& antenna) override;
    // Build 317: transverters kept on the host (anan/AnanXvtr.h).
    ReceiveDispatch requestTransverter(const TransverterRequest& request,
                                       const RadioSetupCompletion& completion = {}) override;
    // ANAN fork build 1065: Radio Setup -> Filters (Voice and CW rows; the
    // digital modes keep the fixed filter). Everything else goes to the base.
    ReceiveDispatch requestRadioSetup(const RadioSetupRequest& request,
                                      const RadioSetupCompletion& completion = {},
                                      const RadioControlFence& current = {}) override;
    // Build 1065: the saved Filters page (AnanRxFilter* keys) to the receivers.
    void applyOperatorFilterTaps(const char* why);
    ReceiveDispatch requestTransmitControl(const TransmitControlRequest& request,
        TunePowerContext context = TunePowerContext::Deferred) override;
    ReceiveDispatch requestSliceAudio(int sliceId, const SliceAudioRequest& request) override;
    ReceiveDispatch requestSliceSquelch(int sliceId, const SliceSquelchRequest& request) override;
    void setSliceSquelch(int sliceId, bool on, int level) override;
    // Host-side CW APF and AGC-off level, per receiver; see Hl2RxDsp.
    void setSliceApf(int sliceId, bool on, int level) override;
    // Handles SliceAgcRequest::Field::OffLevel (the WDSP fixed gain) and drops
    // a recalled AGC mode in DIGU/DIGL; the rest goes to the base, i.e.
    // setSliceAgc().
    void requestSliceAgc(int sliceId, const SliceAgcRequest& request) override;
    void setSliceAudioMute(int sliceId, bool mute) override;
    void setSliceAudioGain(int sliceId, int gainPercent) override;
    void setSliceAudioPan(int sliceId, int panPercent) override;
    void setTxSlice(int sliceId) override;
    void setActiveSlice(int sliceId) override;
    void setPanCenter(const QString& panId, double hz,
                      PanCenterIntent intent) override;
    void setPanBandwidth(const QString& panId, double hz) override;
    void setPanRfGain(const QString& panId, int gainDb) override;
    void setAutoRfGain(bool on);

private:
    // The span change after the throttle settles. The DDC rate is radio-wide
    // (0x00[25:24]), so every panadapter shares one span.
    void applyPanBandwidth(double hz);

public:
    void setPanFrameRate(const QString& panId, int fps) override;
    // The operator's FFT AVG (0..100) and weighted toggle. This backend owns
    // the panadapter's averaging (RFC #5782), so both land in the receiver's
    // Hl2Spectrum; see averageTimeMsForStep() and Hl2Spectrum::setAverageTimeMs().
    void setPanAverage(const QString& panId, int average) override;
    void setPanWeightedAverage(const QString& panId, bool on) override;

    // One FFT AVG step is 10 ms of averaging time constant, so 0..100 spans
    // 0..1 s: the ANAN's unit (AnanBackend's kMsPerAverageStep), so one setting
    // means one time constant on both families. A time, not a frame count: a
    // depth in frames would move with the fps slider. It does not match a Flex,
    // whose `average=` has no documented unit.
    static constexpr int kMsPerAverageStep = 10;
    [[nodiscard]] static constexpr int averageTimeMsForStep(int average) noexcept
    {
        return (average < 0 ? 0 : (average > 100 ? 100 : average)) * kMsPerAverageStep;
    }
    bool createPanadapter() override;
    bool removePanadapter(const QString& panId) override;
    void createNotch(double centerHz, double widthHz) override;
    void setNotch(int notchId, const AetherSDR::NotchDelta& delta) override;
    void removeNotch(int notchId) override;
    void setNotchesEnabled(bool on) override;
    void setKeying(bool key, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void setCwKeying(bool down, bool breakIn, int breakInDelayMs, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    // ANAN fork build 608 (operator, 21.11: "make the macro window; macros or
    // keying may also come from TCI"): a text keyer in the program -- the
    // radio has none -- so CWX text, its F1-F12 macros and TCI cw_msg /
    // cw_macros are keyed here: Morse timing on CwxLocalKeyer's thread, each
    // edge straight to the radio link (the host CW carrier, as a key on the
    // serial port or keyboard), MOX raised as break-in does and dropped after
    // the CW hang time (AnanHangTime, the CW applet).
    QString sendCwText(const QString& text, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void abortCwText(const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void setCwSpeed(int wpm) override;
    // ANAN fork build 851: the radio's CW keyer is on (CW, not TUNE, not a
    // Hermes-Lite 2) -- any thread.
    [[nodiscard]] bool ananRadioKeyerOn() const noexcept;
    // ANAN fork build 912: the frequency the receiver's DDC is tuned to (its
    // NCO, the centre of its I/Q) for a slice; 0 when it has none. GUI thread.
    [[nodiscard]] double ananDdcHzForSlice(int sliceId) const;
    // Build 851: the PC's dot / dash lines to the radio's keyer
    // (P2Transport::setCwPaddleBits) -- any thread.
    void ananCwPaddleBits(bool dot, bool dash);
    void submitTxAudio(const QByteArray& int16Stereo, int sampleRateHz,
                       TxAudioSource source,
                       const TxCoordinator::Context& context) override;
    void setTxPower(int percent) override;
    void setTunePower(int percent) override;
    void setTxFilter(int lowHz, int highHz) override;
    void setMicGain(int level) override;
    // No default argument: defaults on virtuals bind statically and would diverge
    // from the base's. The sole call site passes it explicitly.
    void setTune(bool on, int tunePowerPercent, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion = {}) override;
    void setTxAudioMonitor(bool on) override;
    void setTxFrequency(double hz);
    void setTxDriveLevel(int level);
    // Baseband TX test tone, offsetHz from the carrier, amplitude 0..1.
    // Opt-in only — never enabled by a default.
    void setTxTestTone(double offsetHz, double amplitude, const TxCoordinator::Operation& operation);

    void invokeExtension(const QString& ns, const QString& verb, quint64 requestId,
                         const QVariant& arg) override;

    HealthSnapshot healthSnapshot() const override;
    QVariantList dspChains() const override;

    // LNA gain split (Hl2GainSplit.h). `lnaBaselineDb` is the operator's: stored per
    // band, persisted, written only by setPanRfGain and band-memory restore.
    // `lnaAutoOffsetDb` is a non-negative session-only attenuation below it, owned by
    // the automatic control. The register, Hl2DbReference and panRfGainChanged carry
    // `lnaEffectiveDb`. An offset of 0 restores the operator's number in one action.
    void setLnaAutoOffsetDb(int offsetDb);
    [[nodiscard]] int lnaAutoOffsetDb() const noexcept { return m_lnaAutoOffsetDb; }
    [[nodiscard]] int lnaBaselineDb() const noexcept { return m_lnaGainDb; }
    [[nodiscard]] int lnaEffectiveDb() const noexcept;
    [[nodiscard]] bool autoRfGainEnabled() const noexcept { return m_autoRfGainEnabled; }

    // Max attenuation the loop may apply, in dB below the operator's baseline. The
    // floor belongs to the law: 24 dB for "bandscope" (what a backend starts with)
    // and "probe", 26 for "ramp" and "binary". The 26 was sized from #5354's sweep,
    // whose gain labels read 32 dB low (one unit's defect, #5943), so it is not a
    // measured bound. Everything else in Hl2AutoGainPolicy.h is deliberately not
    // operator-settable.
    void setAutoRfGainFloorDb(int floorDb);
    [[nodiscard]] int autoRfGainFloorDb() const noexcept
    {
        return m_autoGainConfig.maxOffsetDb;
    }
    // The deepest floor the operator may configure: the whole native span, so
    // from any armable baseline the loop can be allowed to dig to the register
    // floor. The default floor belongs to the installed law (above).
    static constexpr int kAutoRfGainFloorMaxDb = hl2::kLnaGainMaxDb - hl2::kLnaGainMinDb;

    // Which Hl2AutoGainPolicy.h configuration the loop runs:
    // "bandscope" (default) bandscopeReleaseConfig(): probing law whose release
    //             needs a measured wideband headroom reading; arms the bandscope gate.
    // "ramp"      3-6 dB attack, 1 dB release on a dwell.
    // "probe"     probingReleaseConfig(): 6 dB both ways; failed probes double the
    //             interval. What "bandscope" degenerates to without the measurement.
    // "binary"    binaryHighLowConfig(): two-state per-band switch.
    // Same state machine, different numbers; selecting a mode installs its floor.
    // "default" names the law a backend starts with. A chosen law and floor are
    // persisted per radio (rfGain); "default" clears the choice. Returns false,
    // changing nothing, on an unknown name.
    bool setAutoRfGainMode(const QString& mode);

    // IAutoRfGainControl (AutoRfGainControl.h), thin forwarders. autoRfGainControl()
    // answers unconditionally; whether to show it is RadioModel::autoRfGain()'s call.
    IAutoRfGainControl* autoRfGainControl() override { return this; }
    void setArmed(bool on) override { setAutoRfGain(on); }
    [[nodiscard]] bool isArmed() const override { return m_autoRfGainEnabled; }
    [[nodiscard]] QString lastArmRefusalReason() const override
    {
        return m_autoRfGainRefusal;
    }
    void setFloorDb(int floorDb) override { setAutoRfGainFloorDb(floorDb); }
    [[nodiscard]] int floorDb() const override { return autoRfGainFloorDb(); }
    [[nodiscard]] int maxFloorDb() const override { return kAutoRfGainFloorMaxDb; }
    bool setLaw(const QString& name) override { return setAutoRfGainMode(name); }
    [[nodiscard]] QString law() const override { return m_autoGainMode; }
    [[nodiscard]] QStringList laws() const override
    {
        // Order is the recommendation: the first is the default. See setAutoRfGainMode.
        return {QStringLiteral("bandscope"), QStringLiteral("ramp"),
                QStringLiteral("probe"), QStringLiteral("binary")};
    }
    [[nodiscard]] QString autoRfGainMode() const { return m_autoGainMode; }

    // The highest baseline from which the automatic control will arm: the top of the
    // native range, so every baseline the slider offers can arm. Outside it the
    // control refuses rather than clamps (#5395): it never moves the operator's number.
    static constexpr int kAutoRfGainMaxBaselineDb = hl2::kLnaGainMaxDb;

    // dspChains()' gather. Static so it cannot reach m_rx: this runs on the I/O
    // thread and m_rx is GUI-thread-owned (push_back/erase reallocate under a
    // reader, #5401). Public as the read-back test seam.
    static QVariantList gatherDspChains(const std::vector<Hl2RxDsp*>& rxDsps,
                                        Hl2TxDsp* txDsp);
    LinkStats linkStats() const override;

    // Point the stream-free telemetry poller at a radio, independent of
    // connectRadio(): the target case is a radio someone else holds. A null address
    // stops the poller and releases its socket. `heldByOther` is the caller's
    // assertion; telemetryLinkState() also reads the radio's own in-use bit.
    void setTelemetryPollTarget(const QHostAddress& addr, bool heldByOther);
    // Borrowed, never owned. Null: this backend does not drive the service.
    void setTelemetryService(Hl2TelemetryService* svc) { m_telemetryService = svc; }

    // Take the model's offline health source if it is ours. The dynamic_cast inside
    // this family is deliberate: RadioModel stays family-blind (#5554 §2.8). A null
    // or foreign source disables the in-band drive; it is not an error.
    void setOfflineHealthSource(IOfflineHealthSource* src) override
    {
        setTelemetryService(dynamic_cast<Hl2TelemetryService*>(src));
    }

signals:
    // Build 222: a receiver's I/Q for TCI (CW Skimmer, SDC, ...): interleaved
    // float32 I/Q in host order (little-endian), centred on the receiver's
    // pan centre, at the rate TCI asked for. Emitted on the I/O thread.
    void tciIqReady(int channel, const QByteArray& iq, int sampleRate);
    // ANAN port: DRM decoder state for a slice, about four times a second
    // while it runs (keys: see Hl2Backend::publishDrm), and each new
    // slideshow picture as sent (JPEG / PNG bytes).
    void drmStatusReady(int sliceId, const QVariantMap& status);
    void drmSlideReady(int sliceId, const QByteArray& image, const QString& name);
    // ANAN-100D port: the PTT of the radio's own microphone. The ANAN does not
    // key itself: the host turns this into an ordinary PTT (RadioModel ->
    // MainWindow), which keys MOX through the TX coordinator.
    void ananHardwarePtt(bool pressed);
    // ANAN-100D port: level of the radio's own microphone (dBFS, before the
    // mic gain), ~20 per second while it is the selected source -- for the
    // Mic/CW level meter, which otherwise shows the computer's microphone.
    void ananCodecMicLevel(float peakDb, float avgDb);
    // ANAN-100D port (06.11): the radio codec's microphone (CDC) for the TX
    // voice chain, 48 kHz mono float -- emitted on the I/O thread while CDC is
    // the source; and whether it is (AudioEngine switches its chain input).
    void ananCodecMicPcm(const QByteArray& float48Mono);
    void ananCodecMicInputChanged(bool cdc);
    // ANAN-100D port: spectrum of the IQ sent to the radio while transmitting
    // (MetisClient::txScopeFrameReady), centre converted to MHz.
    void ananTxScopeFrame(const QList<float>& dbfs, double centreMhz);
    // Connect-time progress for the client-side WDSP build; not on the seam because
    // WDSP is this family's alone. `stage` is operator-facing text without a counter;
    // `done`/`total` count receiver WDSP channel opens (TX opens none). Emitted on
    // the GUI thread.
    void dspSetupProgress(const QString& stage, int done, int total);
    void dspSetupFinished();

private:
    friend struct Hl2DspReadbackTestAccess;
    friend struct Hl2PanCreateTestAccess;
    friend struct Hl2PcmTestAccess;
    friend struct Hl2TxGateTestAccess;
    friend struct Hl2UnkeyHoldTestAccess;
    // Hands receiver 0 a configured Hl2RxDsp so the APF and AGC-off verbs can
    // be followed from the seam into WDSP without a socket.
    friend struct Hl2ApfAgcOffTestAccess;
    // The same hand-off, so hl2_rxdsp_squelch_test follows an LNA change into
    // the squelch gate.
    friend struct Hl2SquelchTestAccess;
    // Delivers one bandscope block through MetisClient's signal and ages the mirror,
    // so converter-row expiry is testable without a radio.
    friend struct Hl2HealthBlockTestAccess;
    // Marks the backend connected and reaches its MetisClient, so the
    // `ioboard.status` verb can be followed to the client and back without a socket.
    friend struct Hl2IoBoardStatusTestAccess;
    // Reads the receive shift/NCO and adds a second receiver's state without a
    // socket or DSP, for hl2_rit_xit_test. Reaches nothing else.
    friend struct Hl2RitXitTestAccess;
    friend struct Hl2Cl1ReferenceTestAccess;
    // Fires link edges through MetisClient's signals and seeds the connect
    // baseline, so hl2_auto_gain_law_test reads the installed law without a radio.
    friend struct Hl2AutoGainLawTestAccess;
    friend struct Hl2SessionMemoryTestAccess;
    // Feeds EP6 status frames to the backend's own MetisClient on its I/O thread,
    // for hl2_hardware_ptt_state_test.
    friend struct Hl2HardwarePttTestAccess;
    // The radio keyed or unkeyed itself (MetisClient::radioPttChanged). Observation
    // only: it publishes the transmit state and mutes receive, and keys nothing.
    void onRadioPttChanged(bool keyed);
    // Emit transmitChanged{mox} when m_keyed || m_radioPtt changes, and only then.
    void publishTransmitState();
    // Reads the snapshot at a chosen instant, so hl2_adc_age_gate_test puts a
    // held slice peak on either side of kSliceStaleMs without waiting.
    friend struct Hl2AdcAgeTestAccess;
    // The snapshot at `nowNs`, on steadyNowNs()'s timeline. The converter rows
    // take their age from it and read no clock, so the age row and the pairing
    // gate describe one instant.
    HealthSnapshot healthSnapshot(std::int64_t nowNs) const;
    void applyKeying(bool key, const TxCoordinator::Operation& operation,
                     const TxCoordinator::Completion& completion, bool cwBreakIn);
    void invalidateTxDspConfiguration();
    // Publish linkStats() on the seam's fixed cadence. Timer-driven so the tick
    // survives the radio going silent, which the heartbeat must detect.
    void publishLinkStats();
    // Re-select the companion filter board's band filter for the current slice
    // frequency. Idempotent and change-gated, so it is safe to call from every
    // path that can move the dial.
    void applyBandFilter(const char* reason);
    // Push the TX frequency to the HL2 IO Board, throttled. Called from
    // applyBandFilter() above its `oc == m_ocFilterByte` early return: the filter
    // byte changes per band, the IO board wants every frequency change.
    void applyIoBoardFrequency();
    // The single point where either throttle edge reaches the wire, so the
    // disconnected guard covers both. Returns false when refused.
    [[nodiscard]] bool sendIoBoardFrequency(quint64 hz);
    // Drop the IO-board schedule on linkDown: armed timer, coalesced value and
    // remembered band all describe a session and must not survive one.
    void resetIoBoardSchedule();
    // Reset every bandscope mirror to "never had one". Called from all three link
    // edges so a snapshot between a drop and the next connect cannot report a dead
    // session's bandscope.
    void resetBandscopeMirrors();
    // Age of the mirrored bandscope block; negative when none has arrived, read as
    // "never observed" by all three readers.
    [[nodiscard]] std::int64_t bandscopeBlockAgeMs() const;
    // Per-band memory (RFC #4603): apply the remembered LNA + drive for freqHz's
    // band and record current values for the band being left. Drive falls back to
    // m_driveDefaultPercent (restored per-profile latch); LNA falls back to
    // hl2::kLnaDefaultGainDb, nothing restored (#5829).
    void applyPerBandStateFor(double freqHz, const char* reason);
    void applyLnaGainDb(int gainDb);   // the one true LNA BASELINE application
    // Push m_lnaGainDb - m_lnaAutoOffsetDb to the register, the dB reference and
    // every pan. Called by both writers of the split (see Hl2GainSplit.h): the
    // baseline path above, and the automatic-offset path below.
    void pushEffectiveLnaGain();
    void rememberCurrentBandState();
    void notifyOperatingStateChanged();

    // The connect's three phases. connectRadio() seeds every member synchronously
    // (hl2_state_restore_test reads currentOperatingState() right after it returns),
    // then beginDspSetup() opens the WDSP channels on the I/O thread without blocking
    // the GUI thread (cold FFTW wisdom costs tens of seconds), and finishDspSetup()
    // resumes on the GUI thread and starts the wire. Every chain is still open before
    // MetisClient::start(), serially: EP2 must not stop (docs/HERMES.md §20.8).
    // finishRateChange() is the GUI-thread half of a rate change, after the build
    // thread has produced new chains and the I/O thread swapped them in; see
    // applyPanBandwidth().
    void finishRateChange(bool ok, quint64 generation, int targetRate,
                          int previousRate,
                          const std::vector<QPointer<Hl2RxDsp>>& covered,
                          std::size_t failedIndex,
                          const std::string& error);


    // Which rate is on the wire (not merely attempted) and which crossing is
    // current. The generation is atomic because the I/O-thread install step checks
    // it last before touching anything live; a superseded crossing installs and
    // publishes nothing. See Hl2RateCommit.h.
    AetherSDR::hl2::RateCommitLedger m_rateLedger {48000};

    void beginDspSetup();
    void armDspSetupWatchdog();
    void onDspSetupWatchdog();

    // State the async build carries across event-loop turns (wire params, RX/TX
    // configs, owning connect). Defined in the .cpp to keep forward declarations.
    struct PendingConnect;
    struct DspSetupResult;
    void finishDspSetup(const DspSetupResult& result);

    std::unique_ptr<PendingConnect> m_pendingConnect;
    // Watches the window between beginDspSetup() returning and finishDspSetup()
    // being posted back — the one stretch of the connect that no other timer
    // covers, because MetisClient's watchdog is armed after it (#5413).
    QTimer* m_dspSetupWatchdog = nullptr;
    // A connect that arrived while m_pendingConnect was still building. Held
    // rather than served inline — see the guard at the top of connectRadio().
    std::unique_ptr<RadioConnectRequest> m_queuedConnect;
    quint64 m_connectGeneration = 0;

    void emitSliceState(int ddc);   // sliceChanged(delta) from a receiver's state
    void emitPanState(int ddc);     // panCenterBandwidthChanged from its NCO + rate
    void emitAllSliceState();
    void emitAllPanState();
    void pushInitialState();
    // Put every receiver's AGC pair where this session should come up: remembered
    // values, else construction defaults (#4909). Called conditionally from
    // connectRadio() only; a same-radio reconnect must not reseed.
    void seedReceiverAgc();
    void defineMeters();

    // Declare/withdraw the S-meter of one receiver above the first. Receiver 0's
    // meter stays in defineMeters() because MeterModel::defineMeter uses the
    // preceding "SLC" definition as context for the TX meters. These are declared at
    // receiver creation, so no meter exists for a receiver that does not.
    void defineSliceLevelMeter(int uiNumber);
    void withdrawSliceLevelMeter(int uiNumber);
    void publishTelemetry(const Hl2Telemetry& t);

    // Drive the poller's LinkState from what the IQ path is doing
    // (Hl2TelemetryCadence.h). Called from publishLinkStats() and connect/disconnect.
    void updateTelemetryPollState();
    // What the IQ path is doing, for both the cadence rule and the health
    // snapshot's attribution row, so they cannot disagree.
    [[nodiscard]] Hl2LinkState telemetryLinkState() const;
    // Clamp 0..100, map onto the drive register, honour the transmit gate.
    // Shared by setTxPower() and setTune() so the mapping exists exactly once.
    void applyDrive(int percent);
    // ANAN fork build 1072: PA protection (Radio Setup -> Radio -> PA
    // Protection). Called with every coupler reading while keyed.
    void paProtectTick(std::optional<double> swr, double fwdWatts);
    void paProtectRelease(const char* why);
    void beginTxTail();
    void cancelTxTail();
    void finishTxTail();
    static double temperatureCelsius(int raw);
    // Coupler counts -> watts is AetherSDR::hl2::directionalWatts() in MetisProtocol.
    // Watts -> dBm for the meter seam, floored so 0 W does not become -inf.
    static double wattsToDbm(double watts);

    MetisClient* m_metis = nullptr;
    // ANAN-100D port: m_ananBoardId is Discovery byte 11 (0 = not yet
    // known; the name then defaults to ANAN-100D).
    std::uint8_t m_ananBoardId = 0;
    // ANAN-100D port: which radio the board is (one board id covers several
    // models; since build 267 the board's default unless forcedly assigned,
    // anan/AnanForcedModel.h).
    anan::AnanModel m_ananModel = anan::AnanModel::Anan100D;
    void resolveAnanModel();
    bool m_ananModelLogged = false;
    // Build 267 (operator, 11.11): "Forcedly assign the radio" -- the operator
    // names the radio type when the board reports the wrong one (a modified
    // ANAN-100D answering Protocol 1 discovery as Hermes). AppSettings
    // "AnanForceModel" (True/False) and "AnanForcedModel" (model key). The
    // transport then drives the session with that model's board profile.
    [[nodiscard]] bool ananForcedModel(anan::AnanModel* out = nullptr) const;
    [[nodiscard]] std::vector<anan::AnanModel> ananModelsForProtocol() const;
    void pushAnanForcedBoard();
    [[nodiscard]] const anan::ModelTraits& ananTraits() const noexcept
    {
        return anan::modelTraits(m_ananModel);
    }
    // Build 277: the board profile of the radio as driven (the forcedly
    // assigned type's, else the reported board's) -- its ADC count and
    // band-filter scheme, the same profile the transport runs the session on.
    [[nodiscard]] anan::BoardProfile ananProfile() const
    {
        return anan::boardProfileFor(ananTraits().boardId).value_or(anan::defaultBoardProfile());
    }
    // Mic connector / ADC2 options of this model to the transport.
    void pushAnanModelOptions();
    // hw.get / hw.set: the model and its connector options.
    [[nodiscard]] QVariantMap ananHwFields() const;
    void applyAnanHwFields(const QVariantMap& in);
    // ANAN fork build 726: the Hermes-Lite 2 settings (Radio Setup, "Hermes
    // Lite settings"; Quisk's set). Stored as "Hl2*" keys; hl2Options() is
    // what the page shows, applyHl2Options() a partial change from it, and
    // pushHl2Options() sends the lot (the board options through
    // applyHardwareOptions, the rest to the transport) at connect.
    [[nodiscard]] static QVariantMap hl2Options();
    void applyHl2Options(const QVariantMap& in);
    void pushHl2Options();
    double m_paVolts = 0.0;
    bool m_havePaVolts = false;
    double m_paAmps = 0.0;
    bool m_havePaAmps = false;
    double m_tuningMinHz = 100'000.0;
    double m_tuningMaxHz = 38'400'000.0;
    struct CapsInputs {   // build 302: what the capability record depends on
        const Hl2DbReference& dbRef;
        const anan::ModelTraits& traits;
        int receiverCeiling = 1;
        std::span<const int> iqRates;
        double tuningMinHz = 0.0;
        double tuningMaxHz = 0.0;
        bool txAllowed = false;
    };
    [[nodiscard]] static RadioCapabilities buildCapabilities(const CapsInputs& in);
    [[nodiscard]] QString radioDisplayName() const;
    // ANAN-100D port: the ANAN's rate ladder.
    [[nodiscard]] std::span<const int> iqRates() const noexcept;
    [[nodiscard]] int maxIqRateHz() const noexcept;
    [[nodiscard]] int nearestIqRateHz(double requestedHz) const noexcept;
    // ANAN-100D port: coupler counts -> watts / SWR for THIS radio (HL2:
    // MetisProtocol's Quisk curve; ANAN-100D: Thetis' Alex bridge formula).
    [[nodiscard]] double couplerWatts(int raw) const noexcept;
    [[nodiscard]] double couplerRevWatts(int raw) const noexcept;
    [[nodiscard]] bool ananOnSixMeters() const noexcept;
    [[nodiscard]] std::optional<double> couplerSwr(int fwdRaw, int revRaw) const noexcept;
    // AGC follows the noise floor (AnanUiState::agcAuto, 04.11): every 500 ms
    // on receive the ceiling is set from the floor + offset and the filter.
    void ananAutoAgcStep(int rx);
    void ananSubAgcStep(int rx);   // build 489: the SPLIT VFO of receiver rx
    void ananPublishAgcGate(int rx);   // build 301
    QElapsedTimer m_ananAgcClock[4];   // build 491: RX3 / RX4 too
    // Build 410: the Auto AGC of the receiver the FTX mode has is frozen, and
    // after the mode it waits for the noise floor to settle (ananAutoAgcStep).
    QElapsedTimer m_ananAgcHold[2];
    double m_ananAgcHoldFloor[2] = {std::numeric_limits<double>::quiet_NaN(),
                                    std::numeric_limits<double>::quiet_NaN()};
    int m_ananAgcHoldStable[2] = {0, 0};
    // ANAN-100D port: per-receiver attenuation and the ADC <-> attenuator
    // rule (AnanUiState.h): RX1 owns its ADC's attenuator; RX2 owns its own
    // only when it listens to the other ADC.
    [[nodiscard]] int ananRxAtt(int rx) const;
    [[nodiscard]] bool ananOwnsAtt(int rx) const;
    void ananPushAttenuators();
    void ananSyncUiState();
    // ANAN fork build 960: the applet's transmit graphic EQ to the TXA
    // equaliser when it changed (or the TX DSP is new).
    void ananPushTxGraphicEq();
    int m_ananAdc[2] = {0, 0};
    bool m_ananAutoOn[2] = {false, false};
    int m_ananAutoAtt[2] = {0, 0};
    int m_ananRx2ManualAtt = 0;
    // AUTO ATT (operator 06.11): the noise floor in dBm / 500 Hz at the ADC
    // (ananNoiseLineStep: from the raw frame, independent of the FFT size, the
    // rate and the zoom), and the receiver's own noise the same way, captured
    // on request with the antenna disconnected (ananOwnNoiseCaptureStep). The
    // target is own + the margin (AnanUiState). The Auto AGC follows the
    // same floor.
    double m_ananShownFloor[4] = {0.0, 0.0, 0.0, 0.0};   // build 491: RX3 / RX4 too
    bool m_ananShownFloorOk[4] = {false, false, false, false};
    // ANAN fork build 1042: the noise line (and what follows it: Auto AGC,
    // the AGC gate) stays where it was through the over and after it until
    // the floor measured is back near it -- see noiseLineHeldAfterOver().
    struct NoiseLineHold {
        bool active = false;          // an over was seen
        qint64 sinceMs = 0;           // first value after the over
        qint64 inBandSinceMs = 0;     // back within kNoiseLineBackDb since
        qint64 stableSinceMs = 0;     // a level of its own since
        double stableRefDb = 0.0;
        double minDb = 0.0;           // the lowest value seen while held
        double maxDb = 0.0;
        int values = 0;
    };
    NoiseLineHold m_noiseLineHold[4];
    bool noiseLineHeldAfterOver(int rx, double nowDb);
    // Build 1044: in DUP the noise line has a value of its own while
    // transmitting (the receivers hear the over), kept from over to over.
    double m_ananShownFloorTx[4] = {0.0, 0.0, 0.0, 0.0};
    bool m_ananShownFloorTxOk[4] = {false, false, false, false};
    void ananNoiseLineOverValue(int rx, double nowDb);
    // Own-noise capture (Setup > Receive): all receivers that own their
    // attenuator at ATT 31 dB for a moment (ananOwnNoiseCaptureStep).
    struct OwnNoiseCapture {
        bool running = false;
        qint64 untilMs = 0;
        bool wanted[2] = {false, false};
        bool done[2] = {false, false};
        QString result;
    };
    OwnNoiseCapture m_ananCapture;
    mutable double m_ananOwnNoiseAdc[2] = {0.0, 0.0};
    mutable bool m_ananOwnNoiseLoaded[2] = {false, false};
    [[nodiscard]] double ananOwnNoiseOfAdc(int adc) const;
    void ananOwnNoiseCaptureStep(int rx, qint64 t);
    QElapsedTimer m_ananOwnClock;
    // Build 359 (diagnostic; operator, 13.11: "on a fast pan drag the floor
    // and the spectrum jump up ~15 dB and stay there for a while"): after an
    // NCO move, what each spectrum frame held for the next 3 s -- one log
    // line per drag ("ANAN pan move RX..."), to see WHAT rises and when.
    struct PanMoveDiag {
        bool active = false;
        QElapsedTimer clock;
        qint64 lastMoveMs = 0;
        int moves = 0;
        double totalHz = 0.0;
        double floorBefore = 0.0;
        int attBefore = 0;
        QString points;
        int frames = 0;
    };
    PanMoveDiag m_panMoveDiag[2];
    void panMoveDiagMove(int ddc, double deltaHz);
    void panMoveDiagFrame(int ddc, const std::vector<float>& bins, std::size_t first, std::size_t keep,
                          double dispOff, int unsettledLo, int unsettledHi);
    // Build 297: viewFirst / viewKeep = the bins of the frame on screen.
    // Build 335: [unsettledLo, unsettledHi) -- bins whose average has not
    // built up yet after a pan move; left out of the statistic.
    void ananNoiseLineStep(int rx, const std::vector<float>& rawDbfs, double rateHz,
                           std::size_t viewFirst, std::size_t viewKeep,
                           int unsettledLo = 0, int unsettledHi = 0,
                           const std::vector<float>* frameDbfs = nullptr);
    [[nodiscard]] int ananAutoAttMarginDb(int rx) const;
    // Build 295: the AUTO attenuator after MicronSDR (autoAttMeasure): the
    // floor averaged over windows of frames made at the commanded ATT, held
    // at an absolute target with a hysteresis; a step that does not lower
    // the floor marks the receiver's own noise and is taken back.
    [[nodiscard]] int ananAutoAttTargetDbm(int rx) const;
    struct AutoAttLoop {
        double acc = 0.0;
        int n = 0;
        qint64 winStartMs = 0;
        qint64 skipUntilMs = 0;   // frames still at the old ATT
        int lastStep = 0;         // the last step, dB of attenuation (+ = more)
        double lastAvg = 0.0;
        bool lowBlock = false;    // no more attenuation: the floor is our own noise
        double lowBlockAvg = 0.0;
        bool moving = false;
    };
    AutoAttLoop m_ananAutoLoop[2];
    void ananAutoAttStep(int rx, double floorCalDbm, qint64 t);
    [[nodiscard]] static double ananRbwTo500HzDb(double rateHz, std::size_t fftSize) noexcept;
    [[nodiscard]] double ananDisplayCalDb() const;
    // Build 1018: the panadapter's ruler options (AnanUiState::panCarrierScale,
    // panScaleAttLna) for receiver ddc, whose trace points have the noise
    // bandwidth enbwHz over a view of viewHz; publishes the marker's terms.
    double ananPanRulerDb(int ddc, double enbwHz, double viewHz);
    // Build 357: the RX Gain of the transverter this receiver is tuned
    // through (0 on the radio's own bands), and the transverter the
    // transmitter is on (nullptr on the radio's own bands).
    [[nodiscard]] double ananXvtrRxGainDb(int ddc) const;
    [[nodiscard]] const anan::Xvtr* ananTxXvtr() const;
    [[nodiscard]] QString ananPaCalKey() const;
    // Build 825: the highest drive byte the model takes (Odyssey-3: 130; 255
    // on the 6 m amateur band; 70 on 160 ... 20 m, build 874); 255 for the
    // others.
    [[nodiscard]] int ananDriveCeiling() const;
    // Build 840: the drive trim of CW from the radio's keyer (-30..+30 %).
    [[nodiscard]] static int ananCwKeyTrimPercent();
    // The receiver's own noise, dBm / 500 Hz at the ADC, without the meter's
    // calibration (published with it as AnanUiState::ownFloorDbm).
    double m_ananOwnNoise[2] = {std::numeric_limits<double>::quiet_NaN(),
                                std::numeric_limits<double>::quiet_NaN()};
    static constexpr int kAnanOwnNoiseMeasureMs = 800;   // averaging, after the settle
    static constexpr int kAnanAttSettleMs = 300;          // frames still at the old ATT
    qint64 m_ananNoiseRestartUntilMs[4] = {0, 0, 0, 0};
    qint64 m_ananNoiseLogMs[4] = {-100000, -100000, -100000, -100000};
    double m_ananSMeterRaw[4] = {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(),
                                 std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
    QElapsedTimer m_ananAutoClock[2];
    int m_ananAdcAttPushed[2] = {-1, -1};
    QHash<QString, int> m_ananPanEcho;
    // ANAN-100D port: RX1/RX2 ADC choice from the ANT panel (AppSettings),
    // pushed to P2Transport when it changes.
    QTimer* m_ananAdcTimer = nullptr;
    // ANAN-100D port: FreeDV ("FDV", libfdv from MicronSDR) on one receiver.
    // FdvState (GUI) picks the slice / sub-mode / callsign; fdvTick() applies
    // them and publishes the engine status back. RX: mixReceiverAudio() runs
    // that receiver's audio through the decoder; TX: submitTxAudio() runs the
    // microphone through the modulator while keyed.
    fdv::FdvEngine* m_fdv = nullptr;
    QTimer* m_fdvTimer = nullptr;
    bool m_fdvInMix = false;
    bool m_fdvStopSent = false;
    int m_fdvTxBandKey = -1;   // build 339: sub-mode whose TX filter is pushed, -1 = not FreeDV
    // Build 343: the speech processing of the microphone ahead of the FreeDV
    // encoder (the compressor PROC uses, with its limiter).
    // Build 374: called on the thread that carries the microphone (anan-tx for
    // the radio's, anan-audio for the computer's), under m_fdvTxMutex -- as
    // are fdvPublishMod() and the encoder call that follows them.
    void fdvSpeechProcess(std::vector<float>& mono);
    // ANAN fork build 719: PROC's own compressor on the computer microphone.
    void procCompProcess(std::vector<float>& mono);
    std::mutex m_fdvTxMutex;
    // The radio microphone's FreeDV block: process, encode, modulate. On the
    // transmit thread (build 374; it crossed the GUI thread before).
    void fdvTxFromRadioMic(std::vector<float> mono, const TxCoordinator::Context& ctx);
    // What submitTxAudio() needs of the GUI's state, for any thread.
    std::atomic<bool> m_micFromRadioIo{false};
    int m_ftxDdc = -1;                         // build 380, GUI thread
    std::atomic<bool> m_ftxMicHoldIo{false};
    std::atomic<bool> m_rttyTxIo{false};   // build 1109: the TX receiver is in RTTY
    std::atomic<float> m_micGainIo{1.0f};
    // Diagnostics of submitTxAudioDirect() (audio thread only): one log line
    // per 5 s of transmission -- the longest time between two blocks of
    // transmit audio is the figure that path exists to keep small.
    QElapsedTimer m_txInDiagClock;
    QElapsedTimer m_txInGapClock;
    int m_txInBlocks = 0;
    qint64 m_txInMaxGapMs = 0;
    bool m_fdvSpeechPrimed = false;
    // Build 350: the level of the speech going into the FreeDV encoder, shown
    // on the ALC gauge (labelled MOD then). Peak since the last publication.
    void fdvPublishMod(const std::vector<float>& mono);
    float m_fdvModPeak = 0.0f;
    QElapsedTimer m_fdvModClock;
    // ANAN-100D port: the radio's codec. Speaker: the existing codec tap
    // (forwardSpeakerAudioToCodec) at "AnanCodecVolume"; microphone: port 1026
    // samples, 48 -> 24 kHz, replace the computer microphone in submitTxAudio()
    // when "AnanMicSource" is 1. "AnanMicBoost": +20 dB at the radio.
    bool m_ananMicFromRadio = false;   // AnanTxEngine modulates the radio mic (TEST only, 06.11)
    // CDC (AnanMicSource 1, 06.11): the radio mic goes through the TX voice
    // chain (AudioEngine), as the computer's does; read on the I/O thread.
    std::atomic<bool> m_ananCodecToChain{false};
    // Its 120 Hz high-pass at 48 kHz (input conditioning, I/O thread).
    double m_cdcHpX1 = 0.0, m_cdcHpX2 = 0.0, m_cdcHpY1 = 0.0, m_cdcHpY2 = 0.0;
public:
    [[nodiscard]] bool ananCodecMicActive() const noexcept { return m_ananCodecToChain.load(); }
private:
    int m_ananMicBoostPushed = -1;
    std::unique_ptr<fdv::HalfbandResampler> m_codecMicDown;
    std::vector<float> m_codecMicScratch;
    // ANAN-100D port: the radio microphone's DC blocker (runs on every
    // sample, keyed or not, so its state has settled before a key) and the
    // per-over fade-in (blank, then a raised-cosine ramp) that keeps the
    // PTT switch's step on the mic line out of the modulator and MON.
    // 2nd-order Butterworth high-pass, 120 Hz at 24 kHz (biquad state).
    float m_codecHpX1 = 0.0f, m_codecHpX2 = 0.0f, m_codecHpY1 = 0.0f, m_codecHpY2 = 0.0f;
    // Mic source TEST (AnanMicSource 2): a two-tone (700 + 1900 Hz, peak
    // full scale) replaces the radio microphone, through the whole voice
    // chain -- the Thetis 2-TONE test.
    bool m_ananTestTone = false;
    double m_testPh1 = 0.0, m_testPh2 = 0.0;
    // Per-over statistics of what the modulator got (log line at unkey).
    double m_overMicPeak = 0.0, m_overMicSumSq = 0.0, m_overLfSumSq = 0.0, m_overLf = 0.0;
    long long m_overMicCount = 0;
    bool m_codecMicWasKeyed = false;
    int m_codecMicKeyedSamples = 0;
    float m_codecMeterPeak = 0.0f;
    double m_codecMeterSumSq = 0.0;
    int m_codecMeterCount = 0;
    void ananApplyCodecSettings();
    // ANAN-100D port: the CW applet's keyer settings -> the FPGA keyer.
    void ananPushCwKeyer();
    void ananPushAdcDitherRandom();   // build 439
    // ANAN fork build 1230: the FM applet's options (AnanFmState.h) -> every
    // receiver's tone squelch, the modulator's CTCSS / deviation / 1750 Hz
    // tone, the repeater offset of the transmitter; its readings back.
    void ananPushFm();
    double m_fmOffsetHz = 0.0;          // build 1230: the applet's offset (FM only)
    double m_fmOffsetApplied = 0.0;     // build 1230: what setTxFrequency() added last
    bool m_fm1750 = false;              // build 1230: the 1750 Hz call tone wanted
    const void* m_fdvLinearDsp = nullptr;   // build 441: the receiver chain FreeDV holds linear
    int m_ananDitherRandomSig = -1;    // build 439
    // ANAN-100D port, unkey test (31.10): what the receivers do from the key
    // to 6 s after the unkey -- 25 ms rows of S-meter, panadapter, AGC gain,
    // DSP in/out; every backend command in that window; RX1 IQ -0.5..+3 s
    // into logs/rxcap-unkey-iq.wav.
    void ananUnkeyEvent(const QString& what);
    void ananUnkeyTraceSample();
    void ananUnkeyTraceDump();
    void ananUnkeyIqFeed(const std::vector<std::complex<float>>& iq);   // I/O thread
    // ANAN-100D port: PROC -> WDSP TXA compressor (radio mic).
    void pushTxCompressor();
    bool m_codecProcOn = false;
    int m_codecProcLevel = 0;
    bool m_txCompPushedOn = false;
    Hl2TxDsp* m_txGeqDsp = nullptr;      // build 717: the TX DSP the graphic EQ was last sent to
    unsigned m_txGeqVersion = 0;
    double m_txCompPushedGain = -1.0;
    // ANAN-100D port: TX capture (txcap-mic.wav, see Hl2Backend.cpp).
    void ananCaptureRaw(const std::vector<float>& raw);
    void ananCaptureMod(const std::vector<float>* mod, std::size_t n);
    void ananCaptureMark(bool radioPtt);
    void ananCaptureWrite();
    bool m_radioPttDown = false;
    int m_ananTxAttPushed = -1;     // AnanTxAttenuationDb last pushed
    std::vector<double> m_trRaw, m_trMod, m_trModPeak;
    double m_trRawSum = 0.0, m_trModSum = 0.0, m_trModPk = 0.0;
    int m_trRawN = 0, m_trModN = 0;
    std::deque<float> m_capPre;
    std::vector<float> m_capRaw;
    std::vector<float> m_capMod;
    bool m_capActive = false;
    bool m_capArmed = false;
    long long m_capPttAt = -1;
    long long m_capKeyAt = -1;
    // ANAN-100D port: PROC for the radio's microphone. The computer microphone
    // is compressed in AudioEngine's ClientComp before submitTxAudio(); the
    // codec microphone never passes there, so it gets its own compressor with
    // the same NOR / DX / DX+ presets (applyCodecProcessor()).
    std::unique_ptr<ClientComp> m_codecComp;
    // Build 719: PROC's compressor (NOR / DX / DX+), separate from the Aether
    // strip's. Processed on the thread that submits the computer's mic audio;
    // set (atomics) from the backend's. The envelope restarts at each key-down
    // through the flag, never by a reset() racing process().
    std::unique_ptr<ClientComp> m_procComp;
    std::atomic<bool> m_procCompResetIo{false};
    std::size_t m_procCompMeterSamples = 0;
    void applyCodecProcessor(bool on, int level);
    // ANAN-100D port: MON. The receivers are muted while keyed, so the
    // operator's own (processed) microphone is played to the computer speaker
    // and the radio's codec at "MON" level while transmitting.
    bool m_monEnabled = false;
    int m_monLevel = 50;
    std::vector<float> m_monScratch;
    // MON: the demodulated transmit signal (24 kHz) to the PC and the codec.
    void ananMonitorTx(const std::vector<float>& mono);
    // Media context of the codec-microphone producer (MainWindow registers it
    // like the computer microphone): codec mic blocks go straight to the
    // modulator, timed by the radio's mic stream, no computer audio involved.
    TxCoordinator::Context m_codecMicContext;
public:
    void setCodecMicContext(const TxCoordinator::Context& context);
    // ANAN-100D port: the title bar's Codec volume, applied at once (it is
    // also re-read from AppSettings by the ANAN timer).
    void setCodecVolumePercent(int pct) { m_hw.speakerLevelPercent = std::clamp(pct, 0, 100); }
    // Build 498 (operator, 18.11: "the codec is too loud, and the PC audio
    // goes through a mixer that takes it down at least 4x"): "Codec Level
    // Compensation" of the radio settings -- one more global level, in dB,
    // for everything sent to the radio's codec (receive mix and monitor).
    // Stored as "AnanCodecLevelCompDb"; 0 = the level of the builds before.
    static constexpr int kCodecCompMinDb = -40;
    static constexpr int kCodecCompMaxDb = 0;    // build 499 (operator: "no plus, it is loud as it is")
    void setCodecLevelCompDb(int db)
    {
        m_codecCompDb = std::clamp(db, kCodecCompMinDb, kCodecCompMaxDb);
        ananPushCodecMix();
    }
private:
    void fdvTick();
    int m_ananAdcPushed[2] = {-1, -1};
    // ANAN-100D port: Alex antennas last pushed (AppSettings "AnanRxAnt" /
    // "AnanTxAnt", 0..2 = ANT1..ANT3).
    // Build 248: "ANT1".."ANT3" -> 0..2, else -1; write an ANT panel setting.
    [[nodiscard]] static int ananAntennaIndex(const QString& token);
    void setAnanAntennaSetting(const QString& key, int index);
    int m_ananRxAntPushed = -1;
    int m_ananTxAntPushed = -1;
    int m_ananXvtrTxPushed = -1;   // build 637: transverter port (Disable PA) as pushed
    QByteArray m_ananOcPushed;
    // ANAN port: the tuned frequency last sent to the transport per DDC, for
    // the User Out RX row (pushAnanTunedFrequencies()).
    std::vector<std::uint32_t> m_ananTunedPushed;
    void pushAnanTunedFrequencies();
    anan::AnanPureSignal* m_ps = nullptr;   // PureSignal (child QObject)
    // ANAN-100D port: MON demodulates the IQ sent to the DUC (I/O thread);
    // wanted = MON on, level > 0, receivers not already monitoring.
    anan::AnanTxMonitor m_txMon;
    std::vector<float> m_txMonOut;
    std::atomic<bool> m_monIoWanted{false};
    int m_ananCfirPushed = -1;   // build 638: the CFIR state pushed (-1 none yet)
    std::size_t m_monDiagN = 0;   // MON samples played this over (GUI thread)
    float m_monDiagPk = 0.0f;   // CFIR on the TXA channel (Thetis, P2)
    // MON wanted / its gain (MON 1..100 -> -40..0 dB), for the transmit thread.
    void ananUpdateMonWanted();
    std::atomic<float> m_monGainIo{0.0f};
    std::atomic<bool> m_keyedIo{false};   // m_keyed for the transmit thread
    // Build 971: a receiver stays audible through this over (Auto Mute off,
    // build 881) -- decided at the key edge; read by the I/O-thread codec mixer.
    std::atomic<bool> m_rxAudibleOnTxIo{false};
    // ANAN-100D port (01.11): the transmit thread (AnanTxEngine + Hl2TxDsp),
    // time critical, clocked by the radio's microphone packets.
    QThread* m_txThread = nullptr;
    static constexpr int kTxPrimeRadioMic = 1536;   // TXA block 1024 + 2 DUC packets
    static constexpr int kTxPrimeComputer = 4096;   // PC-clocked audio: 21 ms
    anan::AnanTxEngine* m_txEngine = nullptr;
    // MON from the transmit thread into the codec mixer's FIFO.
    void ananMonToCodec(const std::vector<float>& mono);
    // txcap-mic.wav, from the engine's capture (GUI thread).
    void ananWriteTxCapture(std::vector<float> raw, std::vector<float> mod, long long pttAt, long long keyAt);
    int m_ananLnaPushed = -1;   // ANAN-100D port: AnanLna last pushed
    QByteArray m_ananCwKeyerPushed;   // ANAN-100D port: last keyer options sent
    // ANAN-100D port: TX receiver in CW -> the host's TX IQ is silence (the
    // FPGA keyer makes the carrier). Written on the GUI thread, read on I/O.
    std::atomic<bool> m_ananCwTxSilent{false};
    bool m_ananPanGuardPending{false};   // a frame fell inside the unkey guard
    // Build 501: the measured roll-off at the edges of the captured span
    // (the spectrumReady handler; logged as "ANAN pan edge profile").
    static constexpr std::size_t kEdgeProfSteps = 12;
    std::array<double, 2 * kEdgeProfSteps> m_edgeProfSum{};
    int m_edgeProfN{0};
    int m_edgeProfSkip{0};
    QElapsedTimer m_edgeProfTimer;
    std::vector<float> m_edgeProfScratch;
    std::array<std::deque<std::pair<qint64, double>>, 4> m_smHist;   // S-meter, before the key
    std::array<double, 4> m_smPreTx{-200.0, -200.0, -200.0, -200.0};
    // Build 1169: the receivers audible on this over (decided at the key
    // edge, as their AGC): their S-meters keep running through it.
    std::array<bool, 4> m_smAudibleOnTx{false, false, false, false};
    QElapsedTimer m_smClock;
    // S-meter rise trace (operator 05.11, "the meter takes long to come up"):
    // when a reading jumps 15 dB over the last 0.6 s minimum, the next 1.2 s
    // of readings (time, WDSP value, published value) go to the log once.
    struct SmTrace {
        qint64 startMs = -1;
        qint64 lastEndMs = -100000;
        double base = 0.0;
        int readings = 0;
        QString line;
    };
    std::array<SmTrace, 4> m_smTrace;
    bool m_ananDuplex{false};
    // Build 194: the radio runs Protocol 1 firmware (rates stop at 384 ksps).
    // Set at connect from the discovery sweep and at linkUp from the transport.
    std::atomic<bool> m_ananP1{false};
    // MicronSDR branch, build 921: the session is a Micron-TRX on USB (the
    // transport's Micron mode, micron/MicronTransport.h): RX0 at 48 kHz only,
    // one receiver. Set at connect from the radio's serial ("MICRON-...").
    std::atomic<bool> m_micron{false};
    // MicronSDR branch, build 925 (element 3: the panorama from the band
    // scope). In the Micron mode a receiver's "NCO" (Receiver::ncoHz) is the
    // band scope's centre (BS0) and the pan's captured band is the band
    // scope's width (panRateHz()), so the pan logic (view, drag, zoom,
    // bounce) runs as for a DDC; RX0 itself is tuned to the slice (the
    // receiver hears its slice at 0 Hz, no WDSP shift but the CW pitch), so a
    // move of the panorama does not touch the sound.
    int m_micronScopeRate{3};                  // BS0 rate code 0..5 (48 .. 1536 kHz)
    std::uint32_t m_micronScopeSentHz{0};      // the BS0 centre last commanded
    int m_micronScopeSentRate{-1};
    double m_micronScopeSentTrueHz{0.0};       // the true RF of that centre
    mutable std::uint32_t m_micronRx0SentHz{0};
    qint64 m_micronLastFrameMs{0};             // the last panadapter frame published
    // Build 930 (Panarama of MicronSDR): the band scope in absolute
    // frequencies -- the smoothed spectrum in its frame's frequencies, the
    // newest frame of every rate (the edges), the noise floor (the rest); the
    // view is composed from them at every view change and every frame.
    struct MicronFrame {
        std::vector<float> db;                 // 4096 bins, display dBm
        double centerHz{0.0};
        double spanHz{0.0};
        int rate{-1};
        qint64 timeMs{0};
        bool valid{false};
    };
    MicronFrame m_micronSm;                    // smoothed (FFT AVG)
    // Build 1043: the smoothed spectrum as it was at key-down, put back
    // kMicronOverGuardMs after the over so it goes on from there.
    MicronFrame m_micronSmPreOver;
    qint64 m_micronOverEndMs{0};               // first frame after the over
    MicronFrame m_micronSmOver;                // build 1044: as the last over left it
    MicronFrame m_micronCache[6];              // newest frame of each rate
    float m_micronNoiseDb{-200.0f};
    std::uint32_t m_micronNoiseRand{0x9E3779B9u};   // build 988: the waterfall's synthetic noise (xorshift)
    float micronNoiseSample();                      // build 988: one point of it (MicronSDR noiseSample)
    // Build 992 (operator, 05.12: "apply these waterfall techniques to the
    // ANAN too"): the ANAN / HL2 rows' noise model per DDC, measured on
    // every row as MicronSDR measures its frames (p10 / p30: the spread and
    // the mean of the noise), smoothed 0.1; and one point of it.
    float m_wfNoiseMeanDb[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float m_wfNoiseSpread[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    bool m_wfNoiseOk[4] = {false, false, false, false};
    std::vector<float> m_wfNoiseScratch;
    void wfNoiseUpdate(int slot, const std::vector<float>& row);
    float wfNoiseSample(int slot);
    bool m_micronAvgLog{false};
    std::vector<double> m_micronAcc;           // the waterfall row: power sum of the frames
    int m_micronAccN{0};
    double m_micronAccCenterHz{0.0};
    double m_micronAccSpanHz{0.0};
    // PA Level Calibration (ANAN Hardware page): see applyDrive().
    int ananPaCalPercent() const;
public:
    // PA power law as its mid-scale point: the drive (% of the calibrated full
    // drive) at slider 50 %, for RF Power and Tune (build 193). Public so the
    // setup page shares the limits and the default.
    static constexpr double kAnanPaMidDriveDefault = 46.7;   // gamma 0.91
    static constexpr double kAnanPaMidDriveMin = 35.0;
    static constexpr double kAnanPaMidDriveMax = 80.0;
    static double ananPaMidDrivePercent();
    // Build 725: the Hermes-Lite 2 keeps its own PA settings (another PA):
    // the calibration "Hl2PaCal_<band>", default 100 % (its 5 W at the full
    // drive, deskHPSDR's PA calibration 38.8 dB), and the slider law
    // "Hl2PaMidDrivePct", default 70.7 % (an ideal PA). Chosen by the radio
    // the session runs (AnanUiState::hermesLite), here and on the setup page.
    static constexpr double kHl2PaMidDriveDefault = 70.7;
    static QString ananPaCalPrefix();
    static int ananPaCalDefault();
    // ANAN fork build 855: the default of one band's PA Level Calibration
    // ("160m" ... "6m") -- the Odyssey-3 its own (operator's measured
    // values), the others ananPaCalDefault().
    static int ananPaCalDefault(const QString& band);
    // Build 855: the CW key drive trim's default (+30 % on the Odyssey-3).
    static int ananCwKeyTrimDefault();
    static QString ananPaMidDriveKey();
    static double ananPaMidDriveDefault();
private:
    double ananFwdDisplayWatts(double watts) const;   // Power Meter Calibration
    int m_ananLastDrivePercent{-1};
    QString m_ananPaCalApplied;   // DUP (Mic applet): pans show the receivers while keyed
    struct AnanUkRow {
        float sMeter = -999.0f, panMax = -999.0f, panFloor = -999.0f;
        float agc = -999.0f, inPk = 0.0f, outPk = 0.0f;
    };
    QTimer* m_ukTimer{nullptr};
    QElapsedTimer m_ukClock;                 // from the unkey
    bool m_ukKeyed{false}, m_ukPost{false};
    std::deque<AnanUkRow> m_ukRows;
    AnanUkRow m_ukCur;
    int m_ukUnkeyRow{-1};
    QStringList m_ukEvents;
    std::atomic<bool> m_ukIqArm{false};
    std::atomic<int> m_ukIqRate{192000};
    bool m_ukIqActive{false};
    std::vector<std::complex<float>> m_ukIqRing, m_ukIq;
    std::size_t m_ukIqPos{0}, m_ukIqMark{0};
    Hl2TxDsp* m_txDsp = nullptr;
    bool m_connected = false;

    // Stream-free telemetry: reads the radio over the alternate control port, on its
    // own socket, when the EP6 path cannot (another client holds it, our stream
    // stalled, or not connected). BORROWED: the service's lifetime is RadioModel's,
    // because it must answer when this backend does not exist.
    Hl2TelemetryService* m_telemetryService = nullptr;
    // What the picker last said about this radio; meaningful only while
    // disconnected (idle radio vs someone else's session).
    bool m_pollTargetHeldByOther = false;
    // When the mirrored EP6 counter last advanced (not a tick-to-tick diff, which
    // aliases two 1 Hz clocks into a false stall; hl2_link_state_alias_test).
    // Restarted from the mirror, so it is independent of the tick rate. Rule and
    // threshold live in Hl2TelemetryCadence.h.
    QElapsedTimer m_rxAdvanceClock;
    // ANAN-100D port: receive-audio diagnostic, logged every 5 s.
    QElapsedTimer m_audioDiagClock;
    quint64 m_audioDiagCalls = 0;
    quint64 m_audioDiagDropped = 0;
    float m_audioDiagPeak = 0.0f;
    quint64 m_rxPacketsAtLastAdvance = 0;
    // Independent of the link-stats cadence on purpose; see the timer's construction.
    static constexpr int kTelemetryPollStateIntervalMs = 1000;

    // Manual frequency calibration (Hl2FreqCal). Every frequency sent to the radio
    // goes through these two: the correction is one scalar and NCO registers cannot
    // be read back, so a bypassing write site mistunes silently. Receiver::sliceFreqHz
    // and ncoHz stay in true RF; only wire and DSP values are scaled.

    // NCO register value (0x01 TX, 0x02+ RX) for a true-RF frequency.
    [[nodiscard]] std::uint32_t ncoCommandHz(double trueHz) const noexcept;
    [[nodiscard]] double xvtrOffsetHz(double rfHz) const noexcept;   // build 317
    void publishTransverters();                                       // build 317
    // DSP shift that puts sliceTrueHz at baseband, given the true-RF NCO. Rounds
    // the NCO command first and computes the shift against that rounded value,
    // so the register's 1 Hz quantisation cancels instead of leaking into audio.
    [[nodiscard]] double dspShiftHz(double sliceTrueHz, double ncoTrueHz) const noexcept;
    // Re-send every NCO (RX banks + TX) from unchanged true-RF state, so a mid-session
    // calibration change is heard immediately.
    void repushAllFrequencies();
    // Clamp, persist, adopt, re-push — the single path for a calibration change
    // whoever asked for it (setup dialog, automation bridge, connect).
    void applyFreqCalPpb(int ppb, bool persist);
    // Enforce "CL1 on means zero manual ppb" — §4 of
    // docs/architecture/hl2-frequency-calibration.md. Returns true when it had to
    // change something, so a live caller knows to re-push frequencies. Called
    // from applyHardwareOptions() AND from connectRadio(), because the two
    // documents are persisted separately and can disagree on disk.
    bool normalizeCl1Calibration(const char* why);
    // Read the actual pending transport snapshot without starting a socket.
    std::optional<std::pair<bool, std::uint32_t>> pendingCl1ReferenceForTest() const;

    // This radio's calibration and the derived scale. 0 / 1.0 is uncalibrated.
    int m_freqCalPpb = 0;
    double m_freqCalScale = 1.0;
    // Build 633: automatic frequency calibration ("freqcal.measure", arg
    // {refHz}), after MicronSDR: the raw IQ of the receiver whose DDC holds the
    // reference is captured (~1.4 s), the carrier found (AnanFreqCalMeasure.h)
    // and the clock error computed; then the new correction is applied and a
    // second capture checks it. GUI thread, except the capture itself: the I/O
    // thread fills m_fcalBuf while m_fcalArmed (it owns the buffer then).
    struct FreqCalRun {
        quint64 requestId = 0;
        double refHz = 0.0;
        int rx = -1;
        double ncoHz = 0.0;      // the receiver's NCO when armed (a retune voids it)
        double regHz = 0.0;      // its register value then (nominal Hz)
        double rateHz = 0.0;
        int oldPpb = 0;
        int pass = 0;            // 1 = measure, 2 = check with the new correction
        double ppb1 = 0.0;
        double offset1 = 0.0, level1 = 0.0, snr1 = 0.0;
        QElapsedTimer clock;
    };
    FreqCalRun m_fcal;
    bool m_fcalBusy = false;
    std::vector<std::complex<float>> m_fcalBuf;
    std::atomic<std::size_t> m_fcalFill{0};
    std::atomic<int> m_fcalRxIo{-1};
    std::atomic<bool> m_fcalArmed{false};
    QTimer* m_fcalPoll = nullptr;
    void freqCalStart(quint64 requestId, double refHz);
    void freqCalArm();
    void freqCalCaptured();
    void freqCalFinish(bool ok, const QString& text, const QVariantMap& result = {});
    // The connected radio's MAC, so calibration is stored per crystal. Empty until
    // connectRadio().
    QString m_radioSerial;

    // Which HL2 variant this is, loaded per radio at connect: a bare HL2, an HL2+ and
    // a SquareSDR 2 look identical on the wire and the dither bit means different
    // things on each. See Hl2HardwareOptions.
    Hl2HardwareOptions m_hw;
    // Adopt a new set: persist (or not), push every field that changed to the
    // wire, and re-evaluate the band filter. The single path for a hardware
    // change whoever asked for it (setup dialog, automation bridge, connect).
    void applyHardwareOptions(const Hl2HardwareOptions& next, bool persist);
    // Raise or clear the gateware ATU request, honouring m_hw.atuGateware.
    // Called from the same two places that start and end a TUNE.
    void applyAtuTuneRequest(bool tuning);
    // Hand the mixed speaker feed to the radio's own codec, resampled to the
    // EP2 rate. No-op unless this radio has a codec.
    // fromMonitor: the MON feed (GUI thread, while keyed). The receive mix
    // goes through the I/O-thread codec mixer below instead whenever that is
    // in charge (m_codecIoMixActive).
    void forwardSpeakerAudioToCodec(const std::vector<float>& mixed, bool fromMonitor = false);
    // Build 375: the body of the above (any thread: no member state but what
    // is passed in), the Codec volume as a linear gain (GUI thread), and the
    // entry for the audio thread with its atomics and its own carry.
    void codecForward(const std::vector<float>& mixed, float speakerGain, float& lastL, float& lastR,
                      bool& havePrev);
    [[nodiscard]] float codecSpeakerGain() const;
    int m_codecCompDb{0};   // build 498: Codec Level Compensation, dB
    void codecForwardAudioThread(const std::vector<float>& mixed);
    std::atomic<bool> m_codecFwdActiveIo{false};
    std::atomic<float> m_codecFwdGainIo{0.0f};
    std::atomic<unsigned> m_codecFwdResetSeq{0};
    unsigned m_codecAtResetSeen = 0;   // audio thread only, as the three below
    float m_codecAtLastL = 0.0f;
    float m_codecAtLastR = 0.0f;
    bool m_codecAtHavePrev = false;

    // ANAN-100D port: the receive audio for the radio's codec is mixed and
    // sent ON THE I/O THREAD, straight from Hl2RxDsp::audioReady, never
    // through the GUI thread: a click on the window's title bar (Windows
    // holds the GUI thread ~0.5 s in DragDetect / the move loop) or a heavy
    // repaint used to starve the codec FIFO in the radio -- gaps and rustle.
    // The GUI thread only publishes the mix parameters (ananPushCodecMix(),
    // ANAN timer and every mute edge). Not used while FDV runs (decoded
    // speech is made on the GUI thread) or while the receivers are muted
    // for TX (MON then feeds the codec from the GUI thread).
    static constexpr int kCodecMixMax = 8;
    static constexpr int kCodecMixSlots = kCodecMixMax + 2;   // build 513: + the sub receivers
    struct CodecMixParams {
        bool active = false;
        float gain = 0.0f;           // linear, the Codec volume law included
        bool law = false;            // ANAN soft knee
        // The codec plays AudioEngine's post-AetherRX output (AnanCodecFeed)
        // instead of this mix: AppSettings "AnanCodecAetherRx", default on
        // since build 567 (off 01.11..566: that audio crossed the GUI thread
        // then; since build 374 it runs on the audio thread).
        bool aetherRx = false;
        // Build 513: [kCodecMixMax + n] is sub receiver n -- the chain of the
        // receiver it belongs to (the key), and its own weights.
        std::array<const void*, kCodecMixSlots> dsp{};   // receiver chain per ddc
        std::array<float, kCodecMixSlots> lw{};
        std::array<float, kCodecMixSlots> rw{};
    };
    std::mutex m_codecMixMutex;
    CodecMixParams m_codecMixParams;   // guarded by m_codecMixMutex
    bool m_codecIoMixActive = false;   // GUI thread's copy of .active
    void ananPushCodecMix();
    // I/O thread only:
    // Build 513: sub = a block of the sub receiver of the receiver whose
    // chain is dsp (queued only; that receiver's block makes the mix).
    void ananIoCodecAudio(const void* dsp, const std::vector<float>& pcm, bool sub = false);
    std::array<std::vector<float>, kCodecMixSlots> m_ioMixQ;
    std::vector<float> m_ioMixOut;
    float m_ioLastL = 0.0f, m_ioLastR = 0.0f;
    bool m_ioHavePrev = false;
    bool m_ioWasActive = false;
    // Build 594: the radio speaker stays on the post-AetherRX feed across an
    // over (the feed has nothing then) instead of falling back to the raw
    // mix, which played a moment of unprocessed audio at the unkey before
    // the feed came back and primed. GUI thread writes, I/O thread reads.
    std::atomic<bool> m_codecRxHeld{false};
    std::atomic<long long> m_codecRxReleaseMs{0};
    bool m_ioFeedUsed = false;   // I/O thread
    // ANAN-100D port: receiver audio blanked on the radio speaker after the
    // radio's own PTT press (samples, 24 kHz stereo); I/O thread only.
    std::size_t m_ioRxBlank = 0;
    std::vector<float> m_ioMonOut;
    std::vector<float> m_ioProcOut;   // post-AetherRX feed, 48 kHz (I/O thread)
    float m_ioMonPrev = 0.0f;
    std::deque<std::int16_t> m_ioSpkHold;   // radio-speaker hold, 80 ms (I/O thread)
    // Speaker capture (txcap-spk.wav), I/O thread only.
    void spkCapture(float gain);
    std::deque<float> m_spkCapPre;
    std::vector<float> m_spkCapPreBuf, m_spkCapBuf, m_spkCap;
    std::atomic<bool> m_spkCapArmed{false};
    bool m_spkCapActive = false;
    std::size_t m_spkCapPressAt = 0;
    // Carry for the 24 -> 48 kHz doubling in forwardSpeakerAudioToCodec(): the last
    // stereo frame of the previous block, so the boundary sample is interpolated.
    float m_codecLastL = 0.0f;
    float m_codecLastR = 0.0f;
    bool m_codecHavePrev = false;

    // One per running DDC, holding only per-receiver state. Anything the hardware
    // shares (sample rate, LNA gain, filter board) stays in the flat members below.
    struct Receiver {
        // Owns its demod + spectrum chain; created on connect, destroyed on disconnect,
        // lives on the I/O thread.
        Hl2RxDsp* dsp = nullptr;
        Hl2RxDsp* binauralDsp = nullptr;   // build 307: the DSP BIN was last sent to
        bool binauralSent = false;
        Hl2RxDsp* geqDsp = nullptr;      // build 717: the DSP the graphic EQ was last sent to
        unsigned geqVersion = 0;
        // ANAN port: the DRM decoder on this receiver (DrmApplet), or null.
        // Shared with the dsp, which feeds it on the I/O thread.
        std::shared_ptr<aether_drm::DrmEngine> drm;
        uint64_t drmSlideSeen = 0;
        int drmJournalinePage = 0;

        // Authoritative RX state (nothing on the wire echoes it). The slice frequency
        // and the NCO are independent: the slice is tuned inside the passband by a WDSP
        // shift, and the NCO moves only when the target would leave the window.
        double sliceFreqHz = 10'000'000.0;   // slice
        double ncoHz       = 10'000'000.0;   // DDC / pan centre
        // True while the NCO sits off the dial only because RIT pushed the
        // receive frequency out of the window (the dial alone fitted), so
        // clearing RIT re-centres it on the dial. A pan drag clears it.
        bool ncoMovedForRit = false;
        // ANAN fork build 326: CTUN OFF ("anan.ctun", only while a TCI client
        // takes this receiver's I/Q with "Center Lock when I/Q" ticked): every
        // tune puts the NCO on the passband's middle, the view on the NCO --
        // the filter stays in the centre and the hardware receiver retunes,
        // as Thetis with CTUN off. See ctunCenter().
        bool ctunOff = false;
        // ANAN-100D port: display zoom -- the span the pan shows, centred on
        // the NCO, 0 = the whole DDC rate. The DDC rate itself is chosen only
        // by the rate buttons ("anan.rate"); a pan bandwidth request zooms.
        double zoomViewHz = 0.0;
        // ANAN port (build 209): the view's centre may sit off the NCO by
        // viewOffsetHz while the view still lies inside the captured band,
        // so a pan drag moves the picture without retuning the DDC. Valid
        // only while ncoHz == viewForNcoHz: any other NCO move re-centres the
        // view on it. See panCenterHz().
        double viewOffsetHz = 0.0;
        double viewForNcoHz = 0.0;

        // RIT / XIT, Hz from the dial. Nothing on the wire echoes them, so
        // emitSliceState() publishes these back as the readout.
        bool ritOn = false;
        int  ritHz = 0;
        bool xitOn = false;
        int  xitHz = 0;

        QString mode = QStringLiteral("USB");
        // Overwritten from defaultPassbandForMode(mode) on the first linkUp of each
        // connect (#4484). These initial values match no mode's passband.
        int filterLowHz = 150;
        int filterHighHz = 3000;
        // Authoritative AGC state, mirroring the DSP defaults in Hl2RxDsp::Config
        // so the first sliceChanged reports what WDSP was actually opened with.
        QString agcMode = QStringLiteral("med");
        int agcThresholdDb = 65;
        // The other modes' AGC, held while DIGU/DIGL run the DIGI group's
        // (followModeAgc(), build 549); restored on leaving them. Empty
        // when nothing is waiting. A receiver seeded from another copies it.
        QString agcModeBeforeDigital;

        // Authoritative noise-blanker state: nothing echoes it, and a rebuilt receiver
        // must be told again. Defaults mirror SliceModel's (off, level 50, zero fill).
        AetherSDR::NoiseBlankerKind nbKind = AetherSDR::NoiseBlankerKind::Off;
        int  nbLevel = 50;
        AetherSDR::NoiseBlankerFill nbFill = AetherSDR::kDefaultNoiseBlankerFill;
        // A restored blanker still to be published once (emitSliceState).
        bool nbEchoPending = false;

        // APF request and AGC-off level, held like the blanker: nothing echoes
        // them and a fresh chain must be told again. Literal defaults match
        // Hl2RxDsp::kDefaultApfLevel / kDefaultAgcOffLevel (the test pins it).
        bool apfOn = false;
        int  apfLevel = 50;
        // ANF request, held the same way. Defaults match SliceModel's (off,
        // level 50) and Hl2RxDsp::kDefaultAnfLevel.
        bool anfOn = false;
        int  anfLevel = 50;
        int  agcOffLevel = 10;

        // The operator's panadapter averaging, held for the same reason: a
        // chain built on reconnect or for an added pan starts at none.
        // panAverage is the operator's 0..100; see averageTimeMsForStep().
        int  panAverage = 0;
        bool panWeightedAverage = false;
        // Build 376: and the panadapter frame rate. It was NOT held: the GUI
        // pushes it once per panadapter, and a chain rebuilt for a reconnect
        // (the panadapter is "reclaimed", nothing is pushed again) ran
        // uncapped -- a spectrum frame per I/Q packet, some 1400 a second.
        int  panFps = 25;

        // Authoritative squelch state, for the blanker's reasons: nothing on
        // this radio echoes it and every rebuilt chain opens with it off.
        // Defaults mirror SliceModel's (off, level 20). The mode decides which
        // WDSP stage carries it — WdspChannel::setSquelch() — not this struct.
        bool squelchOn = false;
        int  squelchLevel = 20;

        // Host-side per-slice audio: the HL2 mixes nothing. gain is a linear multiplier
        // from the operator's 0..100; pan is 0=left .. 50=centre .. 100=right (SliceModel).
        bool audioMuted = false;
        // ANAN fork build 881: muted for this over only (Radio Setup > Auto
        // Mute ... on TX), while other receivers stay audible; the slice's own
        // mute (audioMuted) is untouched. Cleared when the receive audio is
        // released after the over (applyRxAudioMute(false)).
        bool txMuted = false;
        float audioGain = 0.01f;   // build 268: 1 % until the operator sets it
        int audioPanPercent = 50;

        // The IQ rate this chain was built for, or 0. Differs from m_sampleRateHz (the
        // rate being attempted) for the length of a rebuild; finishRateChange()
        // reconciles them on success.
        int configuredRateHz = 0;

        // A pending initial build must not be synchronously reconciled by a rate crossing.
        bool dspBuildInFlight = false;
        // ANAN-100D port: the AGC ceiling from the noise floor (NaN = the
        // manual AGC-T law), see Hl2Backend::ananAutoAgcStep().
        double autoAgcTopDb = std::numeric_limits<double>::quiet_NaN();

        // UI numbers are reused. Only the generation stamped for this DSP can complete it.
        quint64 dspBuildGeneration = 0;

        // Per-receiver S-meter ballistics, so one receiver's signal never moves another's
        // needle.

        SMeterSmoother sMeter;
    };

    // CW BFO. Receiver filter cuts and sliceFreqHz are carrier-relative (the marker
    // is where the CW signal is); the demodulator needs the audio domain. These
    // helpers are the only translation, so every DSP push goes through them; for
    // non-CW modes the BFO is zero and they are the identity.

    // Where a signal on the marker comes out, in Hz of audio: +pitch for CWU,
    // -pitch for CWL, 0 otherwise.
    [[nodiscard]] double cwBfoHz(const QString& mode) const noexcept;
    // The receiver's passband in the demodulator's audio domain: carrier-relative
    // cuts slid up (CWU) or down (CWL) onto the pitch.
    [[nodiscard]] std::pair<double, double> dspFilterHz(const Receiver& r) const noexcept;
    // Moves r's AGC with its mode: off on entering DIGU/DIGL from
    // previousMode, the held AGC on leaving them. Every site that writes
    // Receiver::mode calls it. True when agcMode changed.
    static bool followModeAgc(Receiver& r, const QString& previousMode,
                              const QString& digitalAgc);   // build 549
    // WDSP shift: the slice's offset from the NCO less the BFO, so the marker lands
    // on the pitch.
    [[nodiscard]] double rxShiftHz(const Receiver& r) const noexcept;
    // Where a receiver actually listens: its dial plus its own RIT. Feeds the
    // NCO window and the shift; sliceFreqHz stays the dial.
    [[nodiscard]] double rxTunedHz(const Receiver& r) const noexcept;
    // Re-run one receiver's tune after its RIT changed.
    void retuneReceiver(int ddc);
    // The offset clamped to kRitXitMaxHz, logging when the clamp bites.
    [[nodiscard]] static int clampRitXit(const char* what, int hz);
    // qCInfo naming the receiver and slice an RIT/XIT change landed on.
    void logRitXit(const char* what, int ddc, bool on, int hz) const;
    // SmartCatProtocol's kRitMaxHz. Only SmartCAT clamps to it: SliceModel::
    // setRit() and the VFO's RIT/XIT steppers do not, so an offset past it can
    // reach the setters, and they log when this clamp bites.
    static constexpr int kRitXitMaxHz = 9999;

    // The operator's CW pitch via setCwPitch(). Defaults to TransmitModel's 600.
    int m_cwPitchHz = 600;
    // GUI THREAD ONLY. The sample path reads m_ioDsps instead; see publishIoDsps().
    std::vector<Receiver> m_rx;
    // Whether the last buildReceivers() carried previous receiver state (an
    // auto-reconnect) rather than building fresh. connectRadio()'s AGC seeding needs
    // the difference.
    bool m_rxCarriedState = false;

    // Manual notches, GUI thread only. Above the seam a notch has a stable id; in
    // WDSP it has a positional index that shifts on deletion. This vector keeps
    // WDSP's order, so the index is the position here. Notches are radio-wide: every
    // receiver gets the same set, and a later receiver is seeded (seedNotches).
    struct NotchRecord {
        int id = 0;
        double centerHz = 0.0;
        double widthHz = 0.0;
        bool active = true;
    };
    std::vector<NotchRecord> m_notches;
    // Never reused, so a stale UI reference cannot address a different notch.
    int m_nextNotchId = 1;
    bool m_notchesEnabled = true;

    // Index of `notchId` in m_notches — which IS its WDSP handle — or -1.
    [[nodiscard]] int notchIndexFor(int notchId) const;

    // Session memory beyond the flat fields (Receivers and Notches domains),
    // validated by applyRestoredState() and replayed once per connect by
    // replayRestoredSession(). Index 0 is receiver A; ids in the notches are unused.
    std::vector<Receiver> m_restoredReceivers;
    std::vector<NotchRecord> m_restoredNotches;
    int m_restoredTxReceiver = 0;   // the list index that held transmit
    // Remembered receivers the replay could not reopen (ceiling, failed open).
    // Captured after the live ones so a short connect does not erase them;
    // dropped once the operator adds or closes a receiver.
    std::vector<Receiver> m_replayUnreopened;
    bool m_sessionReplayPending = false;
    void replayRestoredSession();
    // The open receivers' own setpoints from the document, before their DSPs
    // open: receiver A's extras, and the whole entry for any a numRx param opened.
    void seedOpenReceiversFromMemory();
    void seedReceiverExtras(Receiver& r, const Receiver& memory) const;
    [[nodiscard]] static QJsonObject receiverMemoryJson(const Receiver& r);
    // Nullopt for an entry with no usable frequency or mode; other bad fields drop alone.
    [[nodiscard]] std::optional<Receiver> receiverFromMemory(const QJsonObject& o) const;
    // createPanadapter() with the new receiver's state given rather than copied.
    bool addReceiver(const Receiver& seed);
    // Push the whole notch set + tune frequency into a receiver added later.
    void seedNotches(const Receiver& r);
    // Re-point a receiver's notch axis at its current NCO; call wherever ncoHz moves.
    void pushNotchTune(const Receiver& r);
    // Push this receiver's NB state into its chain. Needed wherever a chain is
    // (re)built: a fresh Hl2RxDsp opens with the blanker off.
    void pushNoiseBlanker(const Receiver& r);
    // Same, for the squelch, and needed at the same places for the same reason.
    void pushSquelch(const Receiver& r);
    // Same, for the panadapter averaging (Receiver::panAverage / weighted).
    void pushPanAveraging(const Receiver& r);
    // This receiver's NCO just moved: the averaged bins describe the old
    // frequency axis. Called beside pushNotchTune() at the two retune sites.
    void dropPanAverage(const Receiver& r);
    // ANAN-100D port: display zoom helpers (see Receiver::zoomViewHz).
    [[nodiscard]] double panViewHz(const Receiver& r) const;
    // ANAN port (build 209): the view centre (what the panadapter shows) and
    // its offset from the NCO; see Receiver::viewOffsetHz.
    [[nodiscard]] static double viewOffsetHz(const Receiver& r) noexcept
    {
        return (r.viewOffsetHz != 0.0 && r.viewForNcoHz == r.ncoHz) ? r.viewOffsetHz : 0.0;
    }
    [[nodiscard]] static double panCenterHz(const Receiver& r) noexcept
    {
        return r.ncoHz + viewOffsetHz(r);
    }
    // Retune the DDC of `r` (a pan drag that left the captured band, or the
    // settle after one), keeping the view centre where it is.
    void moveNcoForView(int ddc, Receiver& r, double newNcoHz, double viewCenterHz);
    // MicronSDR branch, build 925: see m_micronScopeRate.
    [[nodiscard]] double panRateHz() const noexcept;
    void micronFitScope(int ddc, Receiver& r, double viewHz);
    void pushMicronScope(const Receiver& r);
    void onMicronScopeFrame(const QList<float>& db, double centerHz, double spanHz, int rate);
    [[nodiscard]] double micronDispOffDb(int rate, double spanHz) const;
    void micronCompose(double f0, double f1, std::size_t points, std::vector<float>& out) const;
    void micronPublishView(bool withRow);
    void micronPublishFloor(double f0, double f1);   // build 931
    // Build 981 (operator, 05.12: AUTO ATT, Auto AGC and the overload
    // indicator on the Micron, "the same sequence as on the ANAN"): the
    // band scope floor (micronPublishFloor) as the ANAN's noise line
    // (ananNoiseLineStep: the shown floor, Auto AGC, the AGC gate, the
    // own-noise capture), and each band scope frame before smoothing as the
    // AUTO attenuator's measurement (ananAutoAttStep).
    void micronNoiseLineStep(double floorDispDbm);
    void micronAutoAttFrame(const std::vector<float>& db, double centerHz, double spanHz,
                            double f0, double f1);
    // Build 326: CTUN OFF -- the NCO for the passband's middle (see Receiver::ctunOff).
    [[nodiscard]] double ctunNcoHz(const Receiver& r) const noexcept;
    // Re-centre a CTUN-off receiver after a filter / mode change; one pan state.
    void ctunCenter(int ddc);
    // Build 1004: a receiver's passband set and pushed (setSliceFilter's
    // body), and the per-mode passband memory.
    void applyReceiverFilter(int ddc, int lowHz, int highHz);
    void loadModeFilterMemory();
    void storeModeFilterMemory();
    QHash<int, QHash<QString, QPair<int, int>>> m_modeFilterMem;
    bool m_modeFilterMemLoaded = false;
    void settlePanViews();
    void applyZoomFftSize(Receiver& r);
    // ANAN-100D port: every receiver's FFT history (average and partial
    // window), whatever its averaging setting -- around an over it holds the
    // transmitter, not the band.
    void dropAllPanHistory();
    // Same, for the APF (centred on the current CW pitch) and the AGC-off level.
    void pushApf(const Receiver& r);
    void pushAnf(const Receiver& r);
    void setSliceAnf(int sliceId, bool on, int level);
    void pushAgcOffLevel(const Receiver& r);

    // I/O THREAD ONLY: the chains the EP6 fan-out feeds, indexed by DDC. Never m_rx,
    // whose push_back/erase can move storage under the fan-out. Rebuilt by
    // publishIoDsps() when the receiver set changes, never per packet.
    std::vector<Hl2RxDsp*> m_ioDsps;
    // Build 222: TCI I/Q taps, one per receiver (DDC index). I/O THREAD ONLY;
    // started / stopped through invokeExtension("hl2", "tci.iq", ...).
    struct TciIqTap {
        int channel = 0;            // 0 = off; the TCI IQ channel (trx + 1)
        int outRate = 0;
        anan::P1PsResampler rs;
        std::vector<double> out;
        std::vector<std::complex<float>> upright;   // build 266: conjugated, view-centred
        QByteArray pending;         // float32 I/Q waiting for a full frame
        double phase = 0.0;         // the view-offset mixer
    };
    static constexpr std::size_t kTciIqTaps = 8;
    std::array<TciIqTap, kTciIqTaps> m_tciTaps;

    // ANAN port: DRM ("drm" extension verb; Receiver::drm).
    QTimer* m_drmTimer = nullptr;
    void drmCommand(const QVariantMap& m);
    void attachDrm(Receiver& r);
    void publishDrm();
    // Written on the GUI thread (emitPanState), read on the I/O thread.
    std::array<std::atomic<double>, kTciIqTaps> m_tciIqOffsetHz{};
    std::atomic<int> m_tciIqInRateHz{48000};
    void tciIqTap(std::size_t ddc, const std::vector<std::complex<float>>& iq);
    // Build 223 (operator, 09.11): transmit only inside the amateur bands of
    // the band plan (sent by MainWindow, "tx.bands"); until it arrives, a
    // built-in table of the amateur bands of all three IARU regions.
    std::vector<std::pair<double, double>> m_txBandsHz;   // [low, high] Hz, GUI thread
    QString m_txBandPlanName;
    double m_txTrueHz = 0.0;            // the TX frequency written last (setTxFrequency)
    double m_txWantedHz = 0.0;          // build 224: the TX frequency asked for (dial + XIT)
    double m_txWantedDialHz = 0.0;      // build 224: its dial, written on unkey if held
    [[nodiscard]] bool hzInAmateurBand(double lo, double hi) const;
    void updateCwBandInhibit();
    [[nodiscard]] double ananMinViewHz() const;   // build 226
    // Build 243: the widest DDC rate the running receivers can share -- the
    // pan's upper bandwidth limit (the [+] rate button), not the current rate.
    [[nodiscard]] int widestRateForReceiversHz() const;
    [[nodiscard]] static int spectrumFftSizeFor(double zoomViewHz, int rateHz);   // build 230
    double m_fwdMeterW = 0.0;   // build 231/232: the power gauge (gliding to the 250 ms peak)
    // Build 857: coupler readings were published since the last unkey (the
    // transport sends them only while it transmits).
    bool m_fwdMetersLive = false;
    std::deque<std::pair<qint64, double>> m_fwdPeakHist;   // build 232: (ms, W) of the last 250 ms
    qint64 m_txBandWarnMs = 0;          // rate limit of the operator warning
    [[nodiscard]] std::pair<double, double> txSpanHz(double hz) const;
    [[nodiscard]] bool txInAmateurBand(double hz) const;
    // Build 1230: with the FM repeater offset in force, the transmitter stays
    // in the band of the receive frequency (the same transverter, or the
    // same band-plan segment on the radio's own bands).
    [[nodiscard]] bool fmOffsetBandOk(double txHz) const;
public:
    // Build 264: the band gate applyKeying() enforces, asked in advance.
    [[nodiscard]] QString transmitRefusalMessage() const override;
private:
    void warnTxOutOfBand(double hz);
    // Build 379: the waterfall's own average (see waterfallSource()). One
    // state per receiver, GUI thread.
    struct WfAverage {
        std::vector<float> db;      // the running average, dBFS per FFT bin
        double ncoHz = 0.0;         // the NCO the bins are placed against
        double rate = 0.0;
        bool tx = false;
        QElapsedTimer clock;        // since the previous frame
    };
    std::array<WfAverage, 8> m_wfAverage;
    const std::vector<float>& waterfallSource(int ddc, const std::vector<float>& raw, double ncoHz,
                                              double rate, bool txOnAir);
    [[nodiscard]] QString transmitRefusalText(double txHz) const;   // build 378
    [[nodiscard]] bool ftxKeyRefused() const;                       // build 383
    [[nodiscard]] bool ftxAttHeld(int rx) const;                     // build 387
    [[nodiscard]] QString ftxKeyRefusalText() const;

    // The four index spaces, never derived from one another (Hl2Receivers.h). GUI
    // thread only; the signal handlers that use it are queued onto this thread.
    Hl2ReceiverMap m_ids;

    // The receiver whose slice is the TX slice: one transmitter, chosen among the
    // receivers.
    int m_txDdc = 0;

    // ANAN fork build 470 (operator, 17.11): SPLIT -- a second VFO on one
    // receiver's panadapter. No DDC of its own: a second demodulator on that
    // receiver's I/Q (Hl2RxDsp::setSubReceiver), a clone of it but for the
    // frequency, published as its own slice (splitUiOf) on the owner's pan.
    // Transmit can sit on it (SplitVfo::tx: the TX NCO on its frequency while
    // the owner holds the transmitter).
    // Build 476 (operator, 17.11: "only the first two slices can have sub
    // receivers; the row is A, A', B, B', C, D"): one SPLIT VFO per receiver
    // for receivers 1 and 2 (slice 0 / 1), both at once if wanted. A' is
    // slice kSplitUiBase (6), B' is slice 7; published with the letters
    // "A'" / "B'" (U+2032).
    static constexpr int kSplitUiBase = 6;
    static constexpr int kSplitOwners = 2;
    struct SplitVfo {
        bool on = false;
        double freqHz = 0.0;
        bool tx = false;
        bool active = false;   // build 496: it is the active VFO of its pair
        int panPercent = 50;   // build 471: the SPLIT receiver's balance
        float gain = 1.0f;     // build 486: its own volume
        int agcThresholdDb = 65;   // build 489: its own AGC-T (by hand)
        double agcTopSent = std::numeric_limits<double>::quiet_NaN();   // the gain its DSP holds
        SMeterSmoother sMeter;   // build 472: its S-meter ballistics
    };
    std::array<SplitVfo, kSplitOwners> m_splits;
    [[nodiscard]] static int splitUiOf(int ownerUi) { return kSplitUiBase + ownerUi; }
    [[nodiscard]] static bool isSplitUi(int sliceId)
    { return sliceId >= kSplitUiBase && sliceId < kSplitUiBase + kSplitOwners; }
    // The running SPLIT VFO of receiver ownerUi / published as sliceId, or null.
    [[nodiscard]] SplitVfo* splitOfOwner(int ownerUi)
    { return ownerUi >= 0 && ownerUi < kSplitOwners && m_splits[static_cast<std::size_t>(ownerUi)].on
          ? &m_splits[static_cast<std::size_t>(ownerUi)] : nullptr; }
    [[nodiscard]] const SplitVfo* splitOfOwner(int ownerUi) const
    { return ownerUi >= 0 && ownerUi < kSplitOwners && m_splits[static_cast<std::size_t>(ownerUi)].on
          ? &m_splits[static_cast<std::size_t>(ownerUi)] : nullptr; }
    [[nodiscard]] SplitVfo* splitByUi(int sliceId)
    { return isSplitUi(sliceId) ? splitOfOwner(sliceId - kSplitUiBase) : nullptr; }
    // Build 471 / 513: the sub receiver's fader and balance, to the mixers
    // (the loudspeaker's and the codec's).
    void pushSplitBalance(int ownerUi);
    // Build 513: the receiver whose sub receiver ownerUi is in the mix (null:
    // it is not), and the sub receiver itself.
    [[nodiscard]] const Receiver* subInMix(int ownerUi, const SplitVfo** spOut = nullptr) const;
    void splitOn(int ownerUi, double hz);
    void splitOff(int ownerUi, const char* why);   // ownerUi < 0: all
    void pushSplitShift(int ownerUi);
    void emitSplitSliceState(int ownerUi);

    // The AGC pair the operator last set, on any receiver: what
    // currentOperatingState() persists, since the restore writes every receiver.
    // Empty mode = untouched this session.
    QString m_agcMode;
    int     m_agcThresholdDb = 0;
    // The remembered AGC-off level per receiver index; -1 = none. It seeds a
    // receiver at connect and when a panadapter opens, and it keeps the level
    // of a receiver that is not open. m_agcOffLevelsLive: the open receivers
    // hold the current levels (set by the seed and by the operator).
    QList<int> m_agcOffLevels;
    bool       m_agcOffLevelsLive = false;
    int  rememberedAgcOffLevel(int receiverIndex) const;
    void rememberAgcOffLevel(int receiverIndex, int level);
    // The serial seedReceiverAgc() last ran for. A different radio is seeded; the
    // same radio reconnecting is not (buildReceivers() kept its live AGC). Empty
    // until the first connect.
    QString m_agcSeededSerial;

    // The receiver the operator is working on, separate from m_txDdc. The HL2 has no
    // selected-receiver notion and echoes nothing, so this is the client's single
    // answer to "the active slice" (a Flex arbitrates it with `slice set N active=1`).
    int m_activeDdc = 0;

    [[nodiscard]] Receiver* rx(int ddc);
    // The AGC ceiling a receiver runs with: the noise-floor law when it is
    // active (ANAN Auto AGC), else the AGC-T law of m_dbRef.
    [[nodiscard]] double agcCeilingFor(const Receiver& r) const;
    [[nodiscard]] const Receiver* rx(int ddc) const;
    // Resolve a seam slice/pan id to a DDC index, or -1. Callers must check;
    // defaulting to receiver 0 would move the wrong panadapter.
    [[nodiscard]] int ddcForSlice(int sliceId) const;
    [[nodiscard]] int ddcForPan(const QString& panId) const;

    // Create/destroy the receiver set. buildReceivers() tears the previous set down
    // first so a reconnect at a different count leaves no orphaned WDSP channels.
    void buildReceivers(int count);
    // Create and wire one receiver's DSP chain at `ddc`. Shared by buildReceivers()
    // and createPanadapter() so both paths wire identically.
    bool openReceiverDsp(int ddc, std::string* error);

    // Snapshot on GUI, mark/swap on I/O, open on the existing DSP build thread.
    // Carry UI number (DDC indices move) plus generation (UI numbers are reused).
    // Derive config here for both initial setup and rate catch-up.
    void startReceiverDspBuild(int uiNumber);
    void finishReceiverDspBuild(int uiNumber, quint64 generation, bool ok,
                                int channelId, int builtRateHz,
                                const std::string& error);
    // Backend-lifetime counter: never reset on reconnect, which also reuses UI ids.
    // releaseReceiverDsps() clears each retiring receiver's stamp before copying it.
    quint64 m_nextDspBuildGeneration = 0;
    // How many receivers this radio may run right now: the board's reported
    // count, capped by the link budget at the current sample rate.
    [[nodiscard]] int receiverCeiling() const;
    // Announce a capability revision only if receiverCeiling() moved (#5594). The
    // ceiling (maxSlices/maxPanadapters) falls on zoom-out: at 384 kHz only 3
    // receivers fit 100BASE-T. Guarded so a zoom drag does not storm announcements.
    void announceReceiverCeilingRevision();
    // Re-evaluate the shared band filter and publish the resulting WIDE state.
    void publishWideState();
    // Destroy the DSP chains but KEEP each receiver's operator-set state. The
    // two have different lifetimes — see buildReceivers().
    void releaseReceiverDsps();
    void tearDownReceivers();

    // Hand the I/O thread a fresh copy of the chains. Call after any change to the
    // receiver set. A copy, not locked access: m_rx is GUI-only and m_ioDsps is
    // I/O-only, so nothing is shared, nothing can deadlock against the
    // BlockingQueuedConnection in createPanadapter(), and TSan has nothing to flag.
    // BLOCKS until the I/O thread has taken the list, because callers destroy chains
    // from the old one on return.
    void publishIoDsps();

    // Withdraw every chain from the sample path and block until taken. Use whenever
    // the receiver set changes shape: a shortened list while the wire still sends
    // the old slot count would feed one receiver another's IQ. Empty is correct
    // whatever the wire sends next.
    void withdrawIoDsps();

    // Shared tail. Takes the list by value so it can never alias m_rx.
    void publishIoDspList(std::vector<Hl2RxDsp*> next);

    // Sum one receiver's audio into the host mix (the HL2 has no on-radio mixer).
    // Build 373: no longer on the audio path -- the mix runs on the audio
    // thread (Hl2AudioMixer, see m_audioMixer). Kept as the reference
    // implementation the unit tests drive (pcm_compatibility_test).
    void mixReceiverAudio(int ddc, const std::vector<float>& pcm);
    // Build 513: the sub receivers in the mixers (Hl2Backend.cpp).
    void mixSubAudio(int ownerUi, const std::vector<float>& pcm);
    // Build 373: the mix parameters as the audio thread needs them (which
    // receivers, faders, balance, the FreeDV receiver, live). Called wherever
    // one of them changes and on the 50 ms tick.
    void pushAudioMix();
    // The FreeDV receiver's modem audio, handed over by the audio thread:
    // decoded here (libfdv is driven from this thread) and sent back.
    void fdvDecodeForMixer(int ddc, const std::vector<float>& pcm);

    // Receive-audio hold. applyRxAudioMute() is the only writer of m_rxAudioMuted
    // and the path for every mute, so the mixer gate and demod mute stay in step.
    // pushInitialState()'s link-up loop also queues setAudioMuted per new receiver,
    // and agrees because applyRxAudioMute() runs later in that function.
    void applyRxAudioMute(bool muted);
    // ANAN fork build 881 (Thetis "Auto Mute RX2 on TX" / "Auto Mute RX1 on
    // VFO B TX"): whether receiver ddc stays audible while transmitting. The
    // transmitting receiver never does; receiver A (slice 0) when another VFO
    // transmits per "Auto Mute RX A on VFO B-D TX"; B ... D per "Auto Mute RX
    // B-D on TX" (build 882: receivers A ... D; A' / B' follow A / B). Both on
    // by default (every receiver muted, as before).
    [[nodiscard]] bool ananRxAudibleOnTx(int ddc) const;
    // Build 881: a receiver that plays (not muted by the operator, not FTX's)
    // stays audible on this transmission.
    [[nodiscard]] bool ananAnyRxAudibleOnTx() const;
    [[nodiscard]] bool ananAnyTxMuted() const;
    // Release the hold, but not before the radio has had time to drop out of
    // transmit. Immediate when the hold is zero. Cancelled by any re-key.
    void releaseRxAudioMuteAfterHold();

    // Per-slice meter name ("SLC:LEVEL" for the first receiver). The suffix on the
    // rest is read back by MeterModel::splitMeterId as the sourceIndex, the only way
    // an index crosses meterUpdate's two-argument signature.
    static QString sliceMeterName(int uiNumber);

    // Meter index for a receiver's "SLC"/"LEVEL". Receiver 0 keeps index 1 (as
    // defineMeters() declares); the rest use a band clear of the fixed 1..9.
    static int sliceLevelMeterIndex(int uiNumber);

    // Mixing scratch: per-receiver samples awaiting peers, and a reused summing
    // buffer (~47 calls/s per receiver).
    std::vector<std::deque<float>> m_mixPending;
    std::array<std::deque<float>, 2> m_mixPendingSub;   // build 513: per sub receiver (kSplitOwners)
    std::vector<float> m_mixAccum;
    // How far ahead the other receivers may get before a starved one is mixed as
    // silence: 2048 samples of interleaved L,R at 24 kHz = 1024 frames, ~43 ms.
    static constexpr std::size_t kMixStarvationSamples = 2048;
    // The DDC rate, which IS the panadapter span (emitPanState). Starts at the
    // narrowest; connectRadio() restores the operator's last span (Hl2Settings).
    // The widest costs ~8x (25.2 vs 3.1 Mbps, 3048 vs 381 packets/s), so it is opted
    // into, never imposed. Radio-wide (0x00[25:24]); bounds the receiver count via
    // kEp6LinkBudgetFraction / maxReceiversAtRate() (4 RX at 384 kHz is ~89 Mbit/s
    // on 100BASE-T, refused).
    int m_sampleRateHz = 48000;
    // Receivers to run: operator request (Hl2Settings), clamped by discovery byte
    // 0x13 and the link budget. Never hardcoded: skimmer gateware reports 9..12,
    // hl2b5up_main reports 4.
    int m_requestedNumRx = 1;
    // The board's count (discovery byte 0x13), or 0 from a short reply. Mirrored
    // here because createPanadapter() answers on this thread.
    int m_boardMaxRx = 0;
    // Guards capabilitiesChanged() against a zoom sweep (#5594); the decision is in
    // Hl2CapabilityAnnouncer.h.
    ReceiverCeilingAnnouncer m_ceilingAnnouncer;
    // Assumed when the board never reported its count. hl2b5up_main is built with
    // NR=4 (variants/hl2b5up_main/hermeslite.v). Erring high would stream all-zero
    // slots that look like a dead antenna.
    static constexpr int kAssumedBoardMaxRx = 4;
    // Zoom-sweep throttle for setPanBandwidth (#4470). A span change is a blocking
    // WDSP rebuild plus a settings write, and a drag crosses every intermediate rate.
    // Leading edge applies at once; later requests inside the cooldown coalesce and
    // the last applies on expiry.
    static constexpr int kBandwidthThrottleMs = 150;
    QTimer* m_bandwidthThrottle = nullptr;
    QTimer* m_zoomFftTimer = nullptr;   // ANAN-100D port: FFT size after a zoom settles
    QTimer* m_panSettleTimer = nullptr; // build 209: view back inside the clean band after a drag
    // Build 653: a Center Lock drag step (anan.lockdrag) is being applied --
    // the receiver rides on the view the drag already placed in the captured
    // band, so its tune must not recentre the NCO (see setSliceFrequency).
    bool m_lockDragStep = false;
    // ANAN fork build 954: setSliceFrequency is moving the view for an edge
    // jump (setPanCenter, Drag) -- setPanCenter's own drag bounce must not
    // retune the receiver back (the two called each other without end).
    bool m_sliceEdgeBounce = false;
    double m_pendingBandwidthHz = 0.0;   // 0 = nothing coalesced

    // The IO board's README asks for at most one frequency update per 0.5 s, only
    // on change. Leading edge queues at once; requests inside the cooldown coalesce
    // and the LAST applies on expiry, never dropped, so the amplifier is not left on
    // the old band. Delivery and relay settling are unacknowledged: this is not an
    // amplifier-ready interlock.
    static constexpr int kIoBoardThrottleMs = 500;
    QTimer* m_ioBoardThrottle = nullptr;
    hl2::IoBoardSchedule m_ioBoardSchedule;
    // The band the IO board was last told (bandKeyForHz()). Empty = nothing told this
    // session, so the first push after connect takes the leading edge. Kept separate
    // from m_currentBandKey, which follows tuning for LNA/drive recall.
    QString m_ioBoardBandKey;

    // Whether this connect already derived the passband from the mode (#4484).
    // pushInitialState() runs on every linkUp, including MetisClient's re-emit after
    // an EP6 silence timeout, which must not reset the operator's filter. Cleared in
    // connectRadio(). Radio-wide: it gates the derivation pass over all receivers.
    bool m_passbandDerivedThisConnect = false;

    // Shared hardware: the HL2 has ONE AD9866, so these are radio-wide.
    // m_lnaGainDb is the operator's BASELINE, not the register (Hl2GainSplit.h): the
    // AD9866 gets this minus m_lnaAutoOffsetDb. Written only by setPanRfGain, the
    // band-memory restore and the connect seed, never by an automatic control.
    int m_lnaGainDb = hl2::kLnaDefaultGainDb;
    // Automatic attenuation below the baseline, dB, never negative. Session state:
    // absent from currentOperatingState() and m_lnaDbByBand so it cannot persist as
    // a chosen gain. Reset to 0 by resetPersistedState().
    int m_lnaAutoOffsetDb = 0;
    // Automatic control (Hl2AutoGainPolicy.h). This flag is "the loop is RUNNING";
    // m_autoRfGainWanted is the operator's wish, OFF by default (no `autoEnabled` key
    // reads false). The shipped +20 dB LNA default is armable; default-on is a
    // separate decision (#5535). No timer: the policy steps on the telemetry publish,
    // so when the stream stops the offset holds; silence is not a clean converter.
    bool m_autoRfGainEnabled = false;
    // The operator's preference, persisted in currentOperatingState()'s rfGain
    // object (family state, per docs/HERMES.md). Stays true when arming is declined,
    // so the next connect from a trusted baseline arms without asking again.
    bool m_autoRfGainWanted = false;
    // Why the last arm attempt was declined; empty otherwise, cleared on success.
    QString m_autoRfGainRefusal;
    AetherSDR::hl2::AutoGainState m_autoGainState;
    AetherSDR::hl2::AutoGainConfig m_autoGainConfig;

    // The loop's visible indicator (#5535 requires it; FrontEndOverload.h).
    // Published only on change, since the inputs move at 10 Hz.
    void publishFrontEndOverload();
    AetherSDR::FrontEndOverload m_lastFrontEndOverload;
    // The configuration's name, for the health row and reset path (the config struct
    // is just numbers). No initialiser: installDefaultAutoGainLaw() sets name and
    // config together, so there is one copy of the default.
    QString m_autoGainMode;
    // Whether the law and the floor are the operator's choice, so only a choice is
    // persisted: a stored default would freeze it against a later build's default.
    bool m_autoGainLawChosen = false;
    bool m_autoGainFloorChosen = false;
    // A law is a name and its numbers, kept as one value so neither is installed
    // without the other.
    struct AutoGainLaw {
        QString name;
        AetherSDR::hl2::AutoGainConfig config;
    };
    // The law a backend starts with: the one source for the constructor,
    // applyRestoredState() and the name "default".
    [[nodiscard]] static AutoGainLaw defaultAutoGainLaw();
    void installDefaultAutoGainLaw();
    // Band and baseline as the loop last saw them, so changes reach the policy as
    // inputs.
    QString m_autoGainBandKey;
    int m_autoGainBaselineDb = 0;
    int m_autoGainSampleRateHz = 0;
    AetherSDR::hl2::AutoGainReason m_autoGainReason =
        AetherSDR::hl2::AutoGainReason::Disarmed;
    // Restarted on every unkey. The policy's post-unkey hold-off is measured
    // from here; invalid means "not keyed since this control was armed".
    QElapsedTimer m_sinceUnkey;
    // Arm or release the bandscope gate for a law that needs the wideband
    // headroom reading. See the definition for the ownership rule.
    void applyBandscopeForAutoGain();
    // True only when the automatic control started the bandscope; disarming must not
    // stop an operator's own `bandscope.enable`.
    bool m_bandscopeOwnedByAutoGain = false;
    // Last J16 open-collector filter byte. 0xFF = nothing sent yet; kOcNone (0x00)
    // is a real value (all relays released).
    int m_ocFilterByte = 0xFF;
    // Owns the LNA gain <-> dBm coupling so a gain change cannot move the trace.
    Hl2DbReference m_dbRef;

    // Wire and DSP thread, off the GUI thread (see MetisClient.h for EP2 pacing).
    // Owned; joined in the destructor.
    QThread* m_ioThread = nullptr;
    // Build 373: the receive-audio mixer and its thread ("anan-audio"), between
    // the demodulators (I/O thread) and the AudioEngine thread -- so that the
    // GUI thread is not on the way of the sound. See Hl2AudioMixer.h.
    QThread* m_audioThread = nullptr;
    Hl2AudioMixer* m_audioMixer = nullptr;
    bool m_audioThreadActive = true;

    // Rate-change build thread. m_ioThread carries the EP2 2 ms pacer, the EP6 drain
    // and every Hl2RxDsp::processIqBlock() via DirectConnection, so a rebuild there
    // would starve audio and stop EP2, which the gateware watchdog answers by halting
    // the stream (docs/HERMES.md §20.8). m_dspBuildContext owns no state; it is the
    // invokeMethod target living on that thread, parentless because moveToThread()
    // refuses a parented object. Same shape as AnanBackend.
    QThread* m_dspBuildThread = nullptr;
    QObject* m_dspBuildContext = nullptr;

    // Process-wide TX availability, decided at construction: interactive runs may
    // transmit; automation defers to AETHER_AUTOMATION_ALLOW_TX. Mirrored into
    // MetisClient, which refuses independently at the wire.
    bool m_txAllowed = false;
    Hl2Telemetry m_telemetry;
    // Cumulative EP6 sequence gaps, mirrored here from MetisClient::dropsUpdated
    // because MetisClient lives on the I/O thread and healthSnapshot() runs on GUI.
    quint64 m_drops = 0;
    // Bandscope (EP4) counters, mirrored the same way. Not on LinkStats: EP4 is
    // HL2-only, so these reach only this backend's healthSnapshot() rows.
    quint64 m_ep4Packets = 0;
    quint64 m_ep4Drops = 0;
    quint64 m_ep4Rewinds = 0;
    quint64 m_ep4Blocks = 0;
    quint64 m_ep4Timeouts = 0;
    // EP6 silence-watchdog recovery counters, mirrored the same way. Link state, not
    // bandscope: resetBandscopeMirrors() leaves them; MetisClient zeroes them at start().
    quint64 m_silenceRecoveryAttempts = 0;
    quint64 m_silenceRecoveriesCompleted = 0;
    // The bandscope gate's state as MetisClient reports it, never our own request.
    bool m_bandscopeEnabled = false;
    // The outstanding `bandscope.frame` requestId, or 0. One at a time: a reply is
    // one 2048-sample snapshot.
    quint64 m_bandscopeFrameRequest = 0;
    // The outstanding `ioboard.status` requestId, or 0. One at a time, because
    // the radio's response register holds one reply.
    quint64 m_ioBoardStatusRequest = 0;
    // The most recent accepted bandscope block, mirrored from
    // MetisClient::bandscopeBlockReady. DISPLAY ONLY (IRadioBackend.h); levels are
    // uncalibrated and pre-DDC, comparable only with the gateware clip flag.
    // `samples == 0` = none seen, so the rows stay absent ("absent means not reported").
    AetherSDR::hl2::Ep4Stats m_bandscopeBlock;
    // When that block arrived. Invalid until the first one does.
    QElapsedTimer m_bandscopeBlockClock;
    // Transport counters mirrored from MetisClient::linkCountersUpdated, held as the
    // seam type: MetisClient is only forward-declared here, and translating in the
    // receive lambda keeps the mapping in one place.
    LinkStats m_link;
    QTimer* m_linkStatsTimer = nullptr;
    // rxPackets at the previous tick; the difference answers "is the radio sending".
    quint64 m_linkRxPacketsAtLastTick = 0;
    static constexpr int kLinkStatsIntervalMs = 1000;
    bool m_adcOverload = false;
    // The overload bit is a per-frame comparator sample that dithers on a strong
    // band. telemetryUpdated is coalesced to 10 Hz (#4449), so the edge gate is
    // followed by a rate limit: warn on the first transition, then once per window
    // with the count of assertions seen at 10 Hz (not comparator edges).
    QElapsedTimer m_adcOverloadClock;
    int m_adcOverloadAssertions = 0;
    static constexpr qint64 kAdcOverloadWarnIntervalMs = 10000;

    // Clip rate with its denominator (see Hl2Telemetry): the per-window pair from
    // MetisClient plus session totals, published in healthSnapshot() and driving
    // nothing. The gateware clears the counter only in the EP6 response cycle, so
    // these stop when the stream stops; m_adcWindowClock says how old the last real
    // observation is (stale zero is not a quiet band).
    int m_adcWindowSamples = 0;
    int m_adcOverloadWindowSamples = 0;
    int m_adcWindowMs = 0;
    quint64 m_adcTotalSamples = 0;
    quint64 m_adcTotalOverloadSamples = 0;
    QElapsedTimer m_adcWindowClock;
    // Session totals of Hl2Telemetry::forwardPowerSamples + forwardPowerSkipped,
    // and of the skipped ones alone. Published in healthSnapshot(), driving
    // nothing; the first is what makes a skipped count of 0 a reading.
    quint64 m_fwdTotalResponses = 0;
    quint64 m_fwdTotalSkipped = 0;
    // Below this many observations a window has no rate, only a numerator.
    static constexpr int kAdcMinWindowSamples = 4;
    bool m_keyed = false;
    // The radio reports its own PTT/key (EP6 ptt_resp). Never an input to keying.
    bool m_radioPtt = false;
    // What transmitChanged last carried as mox: m_keyed || m_radioPtt.
    bool m_publishedTransmit = false;
    bool m_tuning = false;
    // Build 1072: PA protection -- while active the drive is held at
    // m_paProtPercent (slider %, applyDrive), released after 3 s of good SWR.
    bool m_paProtActive = false;
    int m_paProtPercent = 100;
    qint64 m_paProtGoodSinceMs = 0;
    // Build 1124: judged on 500 ms averages, not single readings; the first
    // 500 ms of RF of an over and the 500 ms after a step are not judged.
    qint64 m_paProtRfSinceMs = 0;    // forward power first seen this over (0: none yet)
    qint64 m_paProtWinStartMs = 0;   // the averaging window's start (0: none)
    bool m_paProtSettle = false;     // the window in progress is not judged
    double m_paProtSwrSum = 0.0;
    int m_paProtSwrN = 0;
    double m_paProtFwdSum = 0.0;     // the window's peak forward power
    int m_paProtFwdN = 0;
    void paProtectResetWindow();
    QString m_paProtBandKey;         // build 1125: the TX band the hold belongs to
    TxCoordinator::Operation m_tuneOperation;   // the TUNE carrier's admission
    // Build 1049: the key is held by MOX / PTT (setKeying), not only by the
    // TUNE carrier (setTune keys through applyKeying). A TUNE released while
    // MOX holds the key ends the carrier, not the transmission.
    bool m_moxKeyHeld = false;
    bool m_cwAutoKeyed = false;
    QTimer* m_cwHangTimer = nullptr;
    // ANAN fork build 762: once a minute, per receiver, the panadapter's
    // frame path for the log (see spectrumDiagTick()).
    QTimer* m_specDiagTimer = nullptr;
    std::array<quint64, 4> m_specAccepted{};      // frames reaching the backend
    std::array<quint64, 4> m_specDiagLast[4]{};   // last logged: out / accepted / resets / tolerated
    void spectrumDiagTick();
    TxCoordinator::Operation m_cwHangOperation;
    TxCoordinator::Operation m_lastTxOperation;
    TxCoordinator::Completion m_cwHangCompletion;
    // Build 608: the text keyer (see sendCwText).
    std::unique_ptr<AetherSDR::CwxLocalKeyer> m_cwTextKeyer;
    std::atomic<int> m_cwTextWpm{20};
    std::atomic<quint64> m_cwTextGen{0};
    TxCoordinator::Operation m_cwTextOperation;   // under m_cwTextOpMutex (keyer thread reads it)
    std::mutex m_cwTextOpMutex;
    std::vector<TxCoordinator::Completion> m_cwTextCompletions;
    bool m_cwTextActive = false;
    void cwTextIdle(quint64 gen, int hangOverrideMs = -1);   // build 908: override
    void onHostCwTextDone();   // build 907
    void finishCwTextCompletions();
    bool m_txMonitor = false;
    // The receive-audio hold flag, read by mixReceiverAudio() and mirrored to every
    // Hl2RxDsp by applyRxAudioMute(). Not (m_keyed && !m_txMonitor): on key-up it
    // stays true for m_unkeyUnmuteHoldMs after MOX-off is queued (#5497).
    bool m_rxAudioMuted = false;
    // How long the RX mute outlives the unkey, ms (#5497). Measured, not chosen: W,
    // from demod unmute to the last sample of our own TX reaching it, on one HL2
    // (gateware 74.2) into a dummy load: n = 11, median 59.40 ms, range 51.66-66.15;
    // 70 ms covers all 11 with 3.85 ms spare. Every ms is lost receive (#5498:
    // post-unkey dropout 113.74 -> 250.65 ms median), so do not pad it. In CW full
    // break-in the hold is skipped only when the hang is shorter than it (#5850);
    // applyKeying()'s cwBreakIn arm holds the predicate. A member so tests can zero it.
    static constexpr int kUnkeyUnmuteHoldMs = 70;
    // ANAN fork build 601 (operator, 21.11: "follow Thetis; at most 50 %
    // longer"): the 70 ms above is the HL2's measurement and counts its demod
    // chain. On the ANAN each receiver blanks the over's IQ tail itself, then
    // empties its filters and keeps its own output muted for that
    // (Hl2RxDsp::overTailMs, ~48 ms); the host's hold only has to cover the
    // IQ tail (Hl2RxDsp::kOverInputTailMs). kTxTailHoldMs (band filter, RF
    // drive) keeps the radio's 70 ms.
    static constexpr int kAnanUnkeyUnmuteHoldMs = 25;
    int m_unkeyUnmuteHoldMs = kAnanUnkeyUnmuteHoldMs;
    // Build 632: at a voice / TUNE unkey P2Transport sends zeros and drops
    // MOX RF Delay ms later (the guard gap before the relays). The receivers'
    // release (AGC hold off -- their unkey guard starts there), the unmute
    // hold and the band-filter tail start that much later. CW: 0.
    int m_ananRfDelayMs = 25;     // AnanRfDelayMs, as pushed to the transport
    int m_unkeyRfTailMs = 0;      // this unkey's RF tail, ms
    quint32 m_rxReleaseGen = 0;   // a key cancels a pending receiver release
    // Single-shot, owned, on this thread, so applyKeying() cancels it without a lock.
    QTimer* m_unkeyUnmuteTimer = nullptr;
    // How long the band filter and an owed RF drive wait after the MOX-off is
    // queued. Gateware defaults put the radio's tail at 20 ms FIFO + 12 ms hang
    // (radio.v:934-935; 0x17 is never written); one unit measured 40-54 ms
    // end-to-end, and the RX hold above measured 51.66-66.15 ms of the same
    // tail. Never below kUnkeyUnmuteHoldMs. A member so tests can shorten it.
    static constexpr int kTxTailHoldMs = kUnkeyUnmuteHoldMs;
    int m_txTailHoldMs = kTxTailHoldMs;
    QTimer* m_txTailTimer = nullptr;
    bool m_txTailPending = false;
    // The drive register holds a tune level; the operator's RF drive is owed
    // once no tune carrier or tail is radiating.
    bool m_rfDriveOwed = false;
    // The flags above flip synchronously while setAudioMuted rides a queued
    // connection, so at key-up they claim "sampling" a block early. This gate answers
    // from the reading's stamp instead; healthSnapshot() feeds it to adcPairing().
    hl2::SliceSamplingGate m_sliceSampling;
    bool m_toneFromTune = false;
    // ANAN fork build 975 (operator, 04.12): the TUNE button's right-click
    // "Two Tone" (tune_mode) -- the next TUNE in USB / LSB sends the TXA
    // two-tone (PureSignal's settings, 700 + 1900 Hz) instead of the carrier.
    bool m_tuneTwoTone = false;
    bool m_tuneTwoToneActive = false;   // this TUNE turned the two-tone on
    std::atomic<bool> m_tuneTwoToneIo{false};   // build 1096: the same, for the audio threads
    void ananTuneTwoTone(bool on);
    // Last setTxPower() drive, restored after TUNE. Seeded to TransmitModel's
    // rfPower default so an early TUNE restores something sane.
    int m_rfPowerPercent = 100;
    // The applied drive for the health snapshot (#4912): the raw 0..kTxDriveMax value
    // last handed to MetisClient; negative = never written, row absent. The "gated"
    // row is derived from m_txAllowed at read time.
    int m_txDriveRegister = -1;
    // RFC #4603 state memory. m_restoredState is the validated pre-connect snapshot;
    // the per-band maps (Hl2Bands.h keys) are the session's working copies, with
    // defaults for unvisited bands. m_currentBandKey says which band live edits
    // belong to.
    bool m_haveRestoredState = false;
    RestoredRadioState m_restoredState;
    QMap<QString, int> m_lnaDbByBand;
    QMap<QString, int> m_driveByBand;
    // No m_lnaDefaultDb: the LNA fallback is hl2::kLnaDefaultGainDb (#5829), unlike
    // drive's per-profile m_driveDefaultPercent latch.
    // m_lnaSessionPin: the connect param pinned a gain the start band had stored
    // differently; live value honoured, persistence refused (Hl2BandMemoryPolicy.h).
    // Cleared when the operator changes gain or leaves the start band.
    bool m_lnaSessionPin = false;
    int m_driveDefaultPercent = -1;  // <0: no restored default; leave drive alone
    QString m_currentBandKey;
    // ANAN fork, build 451 (operator, 16.11): drive and TUNE power are
    // remembered per MODE GROUP of the transmit receiver ("mode:SSB",
    // "mode:CW", "mode:AM", "mode:FM", "mode:DIGI" -- the same groups as the
    // tuning step), not per band: band buttons, memories and quick memories
    // change the band and keep the power, so they never fight it. The maps
    // m_driveByBand / m_tuneByBand keep their names and persisted keys but hold
    // these group keys; LNA stays per band.
    QString m_currentPowerKey;
    static QString powerGroupKey(const QString& mode);
    void applyPowerGroupFor(const QString& mode, const char* reason);
    // True while band-memory/restore code drives setTxPower(): only operator intent
    // bootstraps the baseline or records into the per-band map.
    bool m_applyingBandMemory = false;
    // TUNE power per band, with the same first-set baseline rule as drive. -1 in
    // m_tunePowerPercent: nothing known yet, TransmitModel's value stands.
    QMap<QString, int> m_tuneByBand;
    int m_tuneDefaultPercent = -1;
    int m_tunePowerPercent = -1;
    // Records an operator's TUNE power under the current band; false when unchanged.
    bool recordTunePower(int percent);
    // The band's remembered TUNE power, echoed to TransmitModel; nothing when unknown.
    void applyTuneMemoryFor(const QString& bandKey);

    // The operator's TX passband and whether they have set one.
    // defaultTxPassbandForMode() is re-pushed on every mode set and TX-slice move
    // and cannot tell "unchosen" from "chose 300..2700"; the flag keeps an operator
    // passband (e.g. eSSB) across mode changes.
    bool m_txFilterFromOperator = false;
    int m_txFilterLowHz = 300;
    int m_txFilterHighHz = 2700;

    // Loudest mic peak of this transmission, dBFS, for the unkey "went out quiet"
    // diagnostic (the ALC only reduces). -140 is Hl2TxDsp::micPeak's silence floor
    // = nothing measured.
    float m_txMicPeakMaxDbfs = -140.0f;

    // True once this transmission carried client-leveled (TCI/DAX) audio. Gates the
    // unkey mic-gain diagnostic off and is reported in healthSnapshot(). Set in
    // submitTxAudio(), cleared on each key edge in setKeying().
    std::atomic<bool> m_txAudioClientLeveled{false};   // build 374: set off the GUI thread
    // True once this transmission carried EngineGenerated audio (the WSPR pump).
    // Gates the unkey mic-gain diagnostic off: no mic slider is in that path. The
    // AX.25 modem is tagged Microphone, since the slider is its only control.
    std::atomic<bool> m_txAudioEngineGenerated{false};

    // The passband to push at the modulator for `mode`: the operator's if they
    // have chosen one, otherwise that mode's default.
    std::pair<int, int> effectiveTxPassband(const QString& mode) const;
    // Apply that passband and announce it as a TransmitDelta, so the applet shows
    // what the transmitter runs. setTxFilter() is the one push that bypasses this;
    // see the definition.
    void pushTxPassband(const QString& mode);
    int m_lastFwdRaw = -1;

    // Meter ballistics: the S-meter's rate gate and EMA are SMeterSmoother's
    // (WdspSMeter.h), shared with AnanBackend (100 ms tick, attack 0.5, decay 0.15),
    // fed ~47 readings/s at any sample rate. Indices 1..9 are defineMeters()' fixed
    // catalogue; receivers above the first take kSliceLevelMeterBase + uiNumber.
    static constexpr int kSliceLevelMeterBase = 100;
    // S-meter state is per receiver (Receiver::sMeter). PA temperature rides the
    // 10 Hz telemetry and needs only a symmetric EMA against ADC low-bit flicker.
    static constexpr double kPaTempAlpha = 0.2;
    double m_paTempC = 0.0;
    // ANAN-100D port: MON samples (24 kHz mono, MON level applied) waiting
    // for the I/O-thread codec mixer; guarded by m_codecMixMutex.
    std::deque<float> m_monFifo;
    bool m_monPrimed = false;   // under m_codecMixMutex
    // ANAN fork build 1244: the Recorder's Listen for the I/O-thread codec
    // mixer (24 kHz mono, as recorded -- no receiver processing, the codec
    // level applied there), and the receivers held on that path too.
    std::deque<float> m_previewFifo;   // under m_codecMixMutex
    bool m_previewPrimed = false;      // under m_codecMixMutex
    std::atomic<bool> m_previewHoldIo{false};
    // ANAN fork build 971 (operator, 03.12: MON on the radio's speaker "does
    // not react" during the over): what the codec path did with MON this
    // over, logged at the unkey. Under m_codecMixMutex.
    std::size_t m_monCodecPushed = 0;    // samples into the FIFO (transmit thread)
    std::size_t m_monCodecTrimmed = 0;   // dropped at the FIFO cap
    std::size_t m_monCodecPlayed = 0;    // frames mixed into the codec
    std::size_t m_monCodecStarved = 0;   // codec blocks with MON wanted but not primed
    std::size_t m_monCodecUnprimes = 0;
    std::size_t m_monCodecFeedBlocks = 0;   // blocks through the AetherRX feed path
    std::size_t m_monCodecRawBlocks = 0;    // blocks through the raw mix path
    float m_monCodecPk = 0.0f;
    // ANAN-100D port: smoothed supply rail (publishTelemetry).
    double m_supplyVolts = 0.0;
    bool m_haveSupplyVolts = false;
    bool   m_havePaTemp = false;

    // Forward-power peak hold: a PEP ESTIMATE. The HL2 has no peak detector: forward
    // power is one 12-bit slow_adc I2C conversion, round-robined with reverse power,
    // temperature and bias (rtl/slow_adc.v, rtl/control.v ~L262), reported in RADDR 1
    // up to ~190 times a second. Keyed, the input is each publish window's maximum
    // (Hl2Telemetry::forwardPowerPeakRaw); the hold carries it across windows:
    // instant attack, release 0.05 per kTelemetryMinIntervalMs window (~2 s, like an
    // outboard PEP meter), in WATTS because the calibration curve is non-linear. Raw
    // counts are still logged and published. TxApplet's PEP tick (#2561) therefore
    // tracks the gauge fill on an HL2.
    static constexpr double kFwdPeakReleaseAlpha = 0.05;
    double m_fwdPeakWatts = 0.0;

    // Operator's MIC slider position, 0..100 (50 = unity; see setMicGain()), kept
    // for reporting alongside the linear gain it maps to.
    int m_micLevel = 50;

    // Mic level from this radio's restored document, applied once by
    // pushInitialState() (m_txDsp does not exist at applyRestoredState() time).
    // -1 = nothing stored or already consumed; not 0, which is the slider's MUTE
    // (hl2::micSliderToLinear).
    int m_restoredMicLevel = -1;

    // Voice-chain mirrors for healthSnapshot(): originate on the DSP worker and are
    // mirrored on signal delivery, so the GUI thread reads local values and can
    // answer after the over. Also published as meters. NaN = never reported (0 dB
    // of ALC gain is a real state).
    double m_alcGainDb = std::numeric_limits<double>::quiet_NaN();
    double m_alcPeakDbfs = std::numeric_limits<double>::quiet_NaN();
    // The modulator's linear mic gain as echoed by Hl2TxDsp. NaN until confirmed, so
    // "never landed" differs from "landed at unity".
    double m_appliedMicGainLinear = std::numeric_limits<double>::quiet_NaN();

    // The ALC target peak connectRadio() configured, read by healthSnapshot() and
    // setKeying()'s unkey mic diagnostic. The ALC only reduces, so the mic peak is
    // the on-air level up to this target. Seeded with Config's default as a literal
    // (Hl2TxDsp is forward-declared); a static_assert in Hl2Backend.cpp pins them.
    double m_alcTargetPeak = 0.85;

    // The AGC threshold -> WDSP gain ceiling map is
    // Hl2DbReference::kAgcCeilingDbPerUnit via m_dbRef.agcCeilingDb(), so the
    // ceiling is referred to LNA gain like the displayed dBm.

    // Fraction of the half-span the slice may occupy before the NCO re-centres.
    // 0.8 leaves the outer 20% of each side for filter roll-off.
    // ANAN fork build 654 (operator, 23.11: "let's make 90 % clean in the
    // window"): 0.9, the same 90 % as the view (kUsableSpanFraction) -- the
    // measured DDC edge profile is within ~2-3 dB 5 % from the edge.
    static constexpr double kUsablePassbandFraction = 0.9;
    // ANAN fork build 651 (operator, 23.11: "when tuning or dragging takes the
    // filter to the edge, let it bounce back -- not to the centre as now, but
    // to 70 %"): where the receiver lands after a bounce, as a fraction of
    // the half window / half view from the centre, on the SAME side -- the
    // edge it reached (build 652, operator: "not on the other side, that is
    // too far; 70 % is the distance from the centre to the edge").
    static constexpr double kEdgeBounceFraction = 0.7;
    // ANAN fork build 656 (operator, 23.11: "the bounce has to happen when
    // the filter is a little short of the screen's edge"): the bounce fires
    // once the filter's OUTER edge comes within this fraction of the half
    // screen from the centre -- 5 % of the half screen before the edge.
    static constexpr double kEdgeBounceTrigger = 0.95;
    // Ceiling on host-mixed slice audio. N demodulated receivers are summed
    // here, so N loud slices can sum past full scale where one never could.
    static constexpr float kMixCeiling = 1.0f;
    // Centre of SliceModel's 0..100 balance range.
    static constexpr int kAudioPanCentre = 50;

    // AD9866 LNA gain limits, dB: the range ccRxGain() encodes (C4 = 0x40 | (dB + 12),
    // 6-bit), so clamping elsewhere would truncate silently on the wire.
    static constexpr int kLnaGainMinDb  = hl2::kLnaGainMinDb;
    static constexpr int kLnaGainMaxDb  = hl2::kLnaGainMaxDb;
    static constexpr int kLnaGainStepDb = hl2::kLnaGainStepDb;
    // ANAN-100D port: the "RF gain" control's range. On ANAN it is the step
    // attenuator shown as gain: -31..0 dB (attenuation = -gain), default 0.
    static constexpr int kAnanGainMinDb = -31;
    static constexpr int kAnanGainMaxDb = 0;
    // Build 724 (operator, 25.11: "let our attenuator engine be called LNA
    // and drive that LNA, automatically too"): on a Hermes-Lite 2 the same
    // control is its LNA as an attenuation below +48 dB, 0..60 (gain =
    // 48 - attenuation, -12..+48 dB); default +20 dB, the gateware's.
    [[nodiscard]] bool ananIsHl2() const noexcept { return m_ananBoardId == anan::kBoardIdHermesLite; }
    [[nodiscard]] int ananAttMax() const noexcept
    {
        return ananIsHl2() ? anan::kHl2MaxAttenuationDb : anan::kMaxStepAttenuationDb;
    }
    [[nodiscard]] int gainMinDb() const noexcept { return -ananAttMax(); }
    [[nodiscard]] int gainMaxDb() const noexcept { return kAnanGainMaxDb; }
    [[nodiscard]] int gainDefaultDb() const noexcept
    {
        return ananIsHl2() ? -(anan::kHl2GainAtZeroAttDb - hl2::kLnaDefaultGainDb) : 0;
    }

    // TX passband ceiling: Nyquist of the 24 kHz TX AUDIO rate (AudioEngine), not
    // the 48 kHz EP2 rate. Shared by setTxFilter() and applyRestoredState() so a
    // restore admits exactly what the setter can produce.
    static constexpr int kTxAudioMaxHz = 12000;
};

}  // namespace AetherSDR::hl2
