#pragma once

#include "core/dsp/WdspSMeter.h"

#include <QElapsedTimer>
#include <QObject>
#include <QVariantMap>

class QTimer;   // build 1238 (Hl2RxDsp::m_notchTimer)

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <chrono>
#include <cmath>
#include <complex>
#include "core/ftx/FtxBridge.h"
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <vector>

#include "core/backends/hl2/Hl2AdcPairing.h"
#include "core/backends/hl2/Hl2Spectrum.h"

namespace aether_drm { class DrmEngine; }
#include "core/dsp/WdspChannel.h"
#include "core/dsp/WdspProcessTally.h"

namespace AetherSDR::hl2 {

// The HL2 receive DSP stage: turns raw IQ blocks (from MetisClient::iqBlockReady)
// into demodulated audio (WdspChannel), a panadapter spectrum (Hl2Spectrum), and
// an S-meter. Buffers the odd 126-sample EP6 blocks into WdspChannel's fixed
// processing block. Below the seam; the eventual Hl2Backend owns one and runs it
// on the backend's I/O thread. This stage is receive-only — Hl2TxDsp is its
// transmit counterpart — and it MUTES on transmit, clocking its audio channel
// with silence so the pipeline cannot fill with our own signal.
class Hl2RxDsp : public QObject {
    Q_OBJECT

public:
    explicit Hl2RxDsp(QObject* parent = nullptr);
    ~Hl2RxDsp() override;

    // WDSP's internal DSP rate. Constant at 48 kHz and independent of both the
    // HL2 IQ rate and the audio rate — see the note in buildChannel().
    static constexpr int kWdspDspSampleRateHz = 48000;

    // RX filter length. This is also the manual-notch resolution: WDSP's
    // narrowest notch is 1600 / (taps/256) Hz at kWdspDspSampleRateHz, and it
    // WIDENS a narrower request instead of rejecting it. 8192 taps buys a 50 Hz
    // floor (pihpsdr's value); WDSP's own default of 2048 would floor it at
    // 200 Hz, wide enough to swallow a CW signal next to the carrier being
    // notched. Keep kMinNotchWidthHz in step if this changes — the UI offers
    // widths from it.
    // This is the LONG length (rxFilterTapsFor): whenever a notch exists it is
    // in force, so the advertised notch floor derives from it.
    // ANAN fork build 555 (operator, 20.11, after every mode went linear in
    // 554: "shorten all the filters to 4096, then the delays are acceptable"):
    // 4096 -- 42.7 ms of delay in every mode (CW without a notch: 2048,
    // 21.3 ms). The notch floor that follows from it is 100 Hz, not 50: WDSP
    // widens a narrower request, and the UI is told the floor
    // (RadioCapabilities::notchMinWidthHz), so what is drawn is what runs.
    static constexpr int kRxFilterTaps = 4096;
    static constexpr double kMinNotchWidthHz =
        1600.0 / (static_cast<double>(kRxFilterTaps) / 256.0)
        * (static_cast<double>(kWdspDspSampleRateHz) / 48000.0);
    static_assert(kMinNotchWidthHz <= 100.0,
                  "RX filter taps no longer allow a 100 Hz notch (build 555).");

    // RX filter phase per mode (#5498): minimum phase preserves the notch
    // floor and cuts post-unmute return from 128 to 44 ms (AGC off). CW stays
    // linear by the ruling linked in the WDSP patch ledger. Minimum
    // phase costs ~14 ms per filter edit on hl2-io; patch 14 frees its design
    // scratch. See third_party/wdsp/AETHERSDR-PATCHES.md for the measurements.
    // CW's latency is cut by length instead: rxFilterTapsFor().
    // ANAN fork build 440 (operator, 15.11: "does our filter spoil DRM?"):
    // DRM is linear too. DRM feeds Dream the filtered I/Q (no demodulator, no
    // AGC); a minimum-phase +-5 kHz mask (8192 taps at 48 kHz) delays the
    // outer carriers far more than the centre: group delay 0.5 ms at 0 Hz,
    // 2.5 ms at 4.5 kHz, 5.5 / 7.1 ms at 4.8 / 4.85 kHz (the 10 kHz modes'
    // edge carriers) -- past the guard interval (2.67 ms robustness A,
    // 5.33 ms B / C), the same failure as RADE behind the minimum-phase
    // transmit filter (build 418). Linear phase: 85 ms flat, nothing against
    // Dream's 0.8 s of buffering.
    // ANAN fork build 554 (operator, 20.11: "make SSB linear too, at 4096 --
    // then all the filters are linear"): no mode runs minimum phase any more.
    // The price is the filter's delay, (taps - 1) / 2 samples at 48 kHz:
    // 42.7 ms at 4096 (every mode since build 555; 21.3 ms in CW at 2048);
    // twice that while WDSP's second bandpass runs (NR, ANF, SNB).
    [[nodiscard]] static constexpr bool rxMinimumPhaseFor(WdspChannel::Mode mode) noexcept
    {
        static_cast<void>(mode);
        return false;
    }

    // RXA panel gain, applied after the AGC: unity removes WDSP's x4, which put
    // every HL2 mode 12.04 dB past the AGC's level (#5942). Bandpass, speak and
    // mpeak still run between the AGC and the panel, so this bounds no peak.
    static constexpr double kRxPanelGain = 1.0;

    // RX filter length (#5578). Outside CW minimum phase already removed the
    // delay, so length buys nothing there. In CW the length is the latency, so
    // it runs kRxShortFilterTaps unless a notch needs the long filter's floor or
    // the passband is under kRxShortTapsMinWidthHz; 2048 would leave a -33 dB
    // skirt 50 Hz out (hl2_rxdsp_adaptive_taps_test measures each length).
    // Shortening needs kRxTapsHysteresisHz of margin; currentTaps <= 0 = none.
    // ANAN fork build 553 (operator, 20.11: "users say our SSB and CW filters
    // are too steep -- make the filter one step shorter"). The skirt's width
    // is set by the length alone (a windowed design: about 4 * 48000 / taps Hz
    // to the full stopband), so half the taps is a skirt twice as wide:
    //   SSB (LSB / USB): 8192 -> 4096;
    //   CW: 4096 -> 2048, and under kRxShortTapsMinWidthHz 8192 -> 4096.
    // Build 555: the other modes and a receiver with a notch run
    // kRxFilterTaps, which is 4096 too now.
    // Build 583 (operator, 21.11: "all filters 2048, except any with a notch
    // on"): 2048 (21.3 ms) in every mode and every passband; a notch keeps
    // kRxFilterTaps (4096, 42.7 ms), whose length sets the 100 Hz notch floor.
    static constexpr int kRxSsbFilterTaps = 2048;
    static constexpr int kRxShortFilterTaps = 2048;
    static constexpr int kRxCwNarrowFilterTaps = 2048;
    static constexpr double kRxShortTapsMinWidthHz = 100.0;
    static constexpr double kRxTapsHysteresisHz = 20.0;
    [[nodiscard]] static constexpr int rxFilterTapsFor(WdspChannel::Mode mode, double lowHz,
                                                       double highHz, int notchCount,
                                                       int currentTaps = 0) noexcept
    {
        // Build 583: one length for every mode and passband (DRM and DIGI
        // too), the long one only with a notch.
        static_cast<void>(mode);
        static_cast<void>(lowHz);
        static_cast<void>(highHz);
        static_cast<void>(currentTaps);
        return notchCount > 0 ? kRxFilterTaps : kRxShortFilterTaps;
    }

    // ANAN fork build 1065 (operator, 14.12: "Radio Setup -> Filters: make it
    // control the filters, but leave FreeDV and the rest as they are"; the
    // digital modes all stay as they are). The page's Voice and CW rows set the
    // receive filter's length for their modes: 1024 / 2048 / 4096 / 8192 taps
    // from Low Latency to Sharp (10.7 / 21.3 / 42.7 / 85.3 ms at 48 kHz, the
    // skirt halving with each step); Auto (0 here) is rxFilterTapsFor() as
    // before. Voice is LSB, USB, DSB, AM, SAM and FM; CW is CWL and CWU. DIGU
    // and DIGL (FTX, WSJT-X, FreeDV, RADE), DRM and the rest keep
    // rxFilterTapsFor(). A notch still gets at least kRxFilterTaps, whose
    // length is the notch floor the UI is told. Process-wide: one radio per
    // program, the same setting for every receiver (the SPLIT one too).
    static void setOperatorFilterTaps(int voiceTaps, int cwTaps) noexcept
    {
        s_operatorVoiceTaps.store(voiceTaps, std::memory_order_relaxed);
        s_operatorCwTaps.store(cwTaps, std::memory_order_relaxed);
    }
    [[nodiscard]] static int operatorFilterTapsFor(WdspChannel::Mode mode) noexcept
    {
        switch (mode) {
        case WdspChannel::Mode::Lsb: case WdspChannel::Mode::Usb: case WdspChannel::Mode::Dsb:
        case WdspChannel::Mode::Am: case WdspChannel::Mode::Sam: case WdspChannel::Mode::Fm:
            return s_operatorVoiceTaps.load(std::memory_order_relaxed);
        case WdspChannel::Mode::Cwl: case WdspChannel::Mode::Cwu:
            return s_operatorCwTaps.load(std::memory_order_relaxed);
        case WdspChannel::Mode::Digu: case WdspChannel::Mode::Digl: case WdspChannel::Mode::Spec:
        case WdspChannel::Mode::Drm: case WdspChannel::Mode::Wbfm:
            return 0;
        }
        return 0;
    }
    // The length a receiver runs: the operator's for its mode, else the policy.
    [[nodiscard]] static int effectiveFilterTaps(WdspChannel::Mode mode, double lowHz, double highHz,
                                                 int notchCount, int currentTaps = 0) noexcept
    {
        const int chosen = operatorFilterTapsFor(mode);
        if (chosen <= 0)
            return rxFilterTapsFor(mode, lowHz, highHz, notchCount, currentTaps);
        return notchCount > 0 ? std::max(chosen, kRxFilterTaps) : chosen;
    }
    // Re-applies the length after setOperatorFilterTaps() (this receiver and
    // its SPLIT clone).
    Q_INVOKABLE void refreshFilterTaps();

    struct Config {
        int inputSampleRateHz = 48000;   // HL2 IQ sample rate
        // Demodulated-audio rate. 24 kHz because that is AudioEngine's native
        // RX rate (AudioEngine::DEFAULT_SAMPLE_RATE); emitting it directly means
        // the relay hands the engine byte-compatible float32 stereo with no
        // resampling. WDSP does the IF->audio decimation, and every HL2 IQ rate
        // (48/96/192/384 kHz) divides evenly into it.
        int audioSampleRateHz = 24000;
        int dspBlockSize = 1024;         // WdspChannel input/processing block
        int fftSize = 1024;              // panadapter FFT size
        WdspChannel::Mode mode = WdspChannel::Mode::Usb;
        double filterLowHz = 150.0;
        double filterHighHz = 3000.0;
        // RX AGC. WdspChannel's own defaults are mode 3 (medium) and a 120 dB
        // ceiling — 120 dB is the TOP of WDSP's AGC gain range, so leaving it
        // there runs the HL2 wide open and slams the demodulated audio past
        // full scale (measured: peak 3.19, 10% of samples clipping on WWV).
        // 39 dB is the slice model's default threshold of 65 through the
        // 0..100 -> 0..60 dB map (see Hl2Backend::setSliceAgc). Measured clean
        // on live hardware; the previous 65 dB clipped 60% of samples.
        int agcMode = 3;
        double maximumAgcGainDb = 39.0;   // = slice default 65 * 0.6
        // false (live): processIq is non-blocking — real-time input paces WDSP's
        // async worker and audio flows with ~1 block latency. true: processIq
        // waits for each output block. That does not make a burst feed
        // reproducible: flush_iobuffs() drains with a 1 ms timed wait, so the
        // r1/r2 phase is fixed per channel open, not per run (#5629).
        bool blockForOutput = false;
    };

    // (Re)build the WdspChannel + Hl2Spectrum for this config, SYNCHRONOUSLY on
    // this object's own thread. Returns false (and sets error, if given) when the
    // WDSP channel cannot be created.
    //
    // Connect uses this before streaming starts. Live rate changes and added
    // receivers use beginRebuild/buildChannel/installRebuiltChannel so WDSP
    // setup does not hold the I/O pacer (docs/HERMES.md §22.4).
    Q_INVOKABLE bool configure(const Config& config, std::string* error = nullptr);

    // Asynchronous rebuild: build off-thread, swap on-thread. MetisClient's EP2
    // pacing, EP6 drain and every Hl2RxDsp share one I/O thread, so a build on
    // it would stall every receiver and stop EP2, which the gateware watchdog
    // answers by halting the stream (docs/HERMES.md §20.8). Same trio as
    // AnanRxDsp: build first, disturb the session second.

    // What buildChannel() produced. Move-only (owns two unique_ptrs) and free
    // of any reference to the Hl2RxDsp it will be installed into, which is what
    // makes it safe to carry between threads.
    struct RebuildResult {
        std::unique_ptr<WdspChannel> channel;
        std::unique_ptr<Hl2Spectrum> spectrum;
        std::size_t outputBlockSize = 0;
        // The Config this was actually built for. installRebuiltChannel() takes
        // the GEOMETRY from here (rate, block size, FFT size) because that is
        // what the new channel physically is, and leaves the operator-facing
        // fields to m_config, which may have moved while the build ran.
        Config built;
        // The noise-blanker request the channel was OPENED with, so
        // installRebuiltChannel() can tell whether the operator moved it
        // mid-build and needs a live push after the swap.
        WdspChannel::NoiseBlanker builtNbKind = WdspChannel::NoiseBlanker::Off;
        int builtNbLevel = 50;
        WdspChannel::NoiseBlankerFill builtNbFill =
            WdspChannel::NoiseBlankerFill::Zero;
        std::string error;   // set iff channel == nullptr
    };

    // The slow half of configure() (OpenChannel, FFTW planning) with nothing of
    // `this` in it, so it may run on another thread while the installed channel
    // keeps producing audio. The blanker triple is passed in because the channel
    // is opened with it; the caller snapshots it on this object's thread inside
    // beginRebuild()'s turn.
    [[nodiscard]] static RebuildResult buildChannel(
        const Config& config, WdspChannel::NoiseBlanker noiseBlanker,
        int noiseBlankerLevel, WdspChannel::NoiseBlankerFill noiseBlankerFill);

    // Marks a rebuild in flight and seeds the operator-facing half of m_config
    // from the build's snapshot. Call on this object's thread BEFORE the build.
    // While a rebuild is in flight, control verbs update mirrors only: pushing
    // to WDSP would block this I/O thread on WdspChannel.cpp's process-wide
    // g_setupMutex, which the build holds. installRebuiltChannel() re-applies
    // them. Geometry fields (rates, block and FFT size) are left alone because
    // they describe the still-running channel until the swap. Counted, not a
    // flag: two rebuilds can be outstanding at once.
    Q_INVOKABLE void beginRebuild(const Config& config);

    // Give up on a rebuild that will never be installed — it failed, or a newer
    // one superseded it. Balances beginRebuild(); touches nothing else, so the
    // running channel and every mirror are exactly as they were.
    Q_INVOKABLE void abandonRebuild();

    // Swap a built RebuildResult in as the active channel, on this object's
    // thread. Not Q_INVOKABLE: RebuildResult is move-only and moc's dispatch
    // copy-constructs by-value arguments. Returns false, leaving the current
    // channel untouched, if result.channel is null. Always balances
    // beginRebuild().
    bool installRebuiltChannel(RebuildResult result);

    Q_INVOKABLE void setMode(WdspChannel::Mode mode);
    Q_INVOKABLE void setFilter(double lowHz, double highHz);
    // Runtime AGC change. agcMode is the WDSP RXA AGC mode; maximumGainDb is
    // the AGC ceiling. Kept in m_config so a later reconfigure() (rate change)
    // rebuilds the channel with the operator's current AGC rather than the
    // construction-time default.
    Q_INVOKABLE void setAgc(int agcMode, double maximumGainDb);
    // Build 307: binaural audio (RX applet BIN); kept across channel rebuilds.
    Q_INVOKABLE void setBinaural(bool on);
    // ANAN fork build 717: the applet's graphic EQ on this receiver's WDSP
    // equaliser (WdspChannel::setGraphicEq); kept across channel rebuilds and
    // given to the SPLIT receiver. DSP thread (the backend queues a lambda).
    void setGraphicEq(bool on, const std::array<double, 8>& gainsDb);
    // RX frequency shift in Hz relative to the NCO — how the backend tunes the
    // slice inside the passband without moving the DDC. Kept in m_config so a
    // later reconfigure() rebuilds the channel with the operator's offset.
    Q_INVOKABLE void setShift(double shiftHz);

    // ANAN fork build 470 (operator, 17.11): the SPLIT receiver -- a second
    // demodulator on THIS receiver's I/Q (no DDC of its own), a clone of it in
    // everything but its frequency: every control verb below is applied to it
    // as well, its WDSP shift is its own (setSubShift). It draws no spectrum.
    // Built off this thread like a rebuild (the I/O pacer is not held), and
    // rebuilt with this receiver.
    //
    // Build 513 (operator, 19.11: "I turn the main receiver's volume down to
    // zero and the sub receiver's goes with it; every receiver, the sub
    // receivers too, must have its own volume and balance"). OUR ERROR in
    // 470 / 471 / 486: the sub receiver's audio was ADDED to this receiver's
    // here, so everything after this point -- every mixer's fader, balance
    // and mute for this receiver, the per-slice feed to TCI -- treated the
    // two as one signal; 486's "sub / main" ratio only hid that, and gave
    // silence with the main volume at zero. The sub receiver's audio now
    // leaves as a stream of its own (subAudioReady), and the mixers give it
    // its own fader and balance like any other receiver's.
    Q_INVOKABLE void setSubReceiver(bool on, double shiftHz);
    Q_INVOKABLE void setSubShift(double shiftHz);
    // Build 489: the SPLIT receiver's own AGC gain (its own threshold, by
    // hand or from the noise floor + its NF+); NaN: this receiver's.
    Q_INVOKABLE void setSubAgcGain(double maximumGainDb);
    [[nodiscard]] bool hasSubReceiver() const noexcept { return m_sub != nullptr; }
    // Cap panadapter frames per second; fps <= 0 removes the cap. The FFT is
    // skipped when a frame is not due: the natural rate is IQ rate / FFT size
    // (47 fps at 48 kHz, 375 fps at 384 kHz), so limiting here rather than
    // downstream saves the FFT work. Wall-clock based, so it holds across a
    // sample-rate change.
    Q_INVOKABLE void setSpectrumRateFps(int fps);

    // Panadapter averaging: the operator's FFT AVG as a time constant in ms
    // (0 = none) and the weighted toggle as the averaging domain (true =
    // log-recursive, false = power); see Hl2Spectrum. Held here, not in Config,
    // and re-applied in installChannel(): every zoom builds a fresh Hl2Spectrum.
    Q_INVOKABLE void setSpectrumAverageMs(int ms);
    Q_INVOKABLE void setSpectrumLogAverage(bool on);
    // The NCO moved: forget the running average and the held partial window, so
    // old-axis IQ does not ghost across the new axis. Not a transport gap, which
    // keeps the average (see Hl2Spectrum::reset()).
    Q_INVOKABLE void dropSpectrumAverage();
    // ANAN-100D port: panadapter FFT size for the display zoom (Hl2Backend
    // crops the bins to the zoomed view and asks for more of them). Builds a
    // fresh Hl2Spectrum at the current rate; DSP thread.
    Q_INVOKABLE void setSpectrumFftSize(int fftSize);
    // ANAN-100D port: the NCO moved by deltaHz -- shift the spectrum average
    // (Hl2Spectrum::shiftBins) rather than dropping it. DSP thread.
    Q_INVOKABLE void shiftSpectrum(double deltaHz);
    // ANAN port (build 209): the backend retuned the DDC by deltaHz (and sent
    // the matching shift). IQ already on its way was taken on the old NCO:
    // for kNcoMoveSettleMs the spectrum is not fed (its average is moved by
    // deltaHz now) and the audio dips -- a short fade, silence, fade back --
    // over the time the shift and the IQ disagree.
    Q_INVOKABLE void ncoMoved(double deltaHz, bool holdFrame);   // build 557: holdFrame
    // ANAN fork build 335: the averaged bins of the last emitted frame that
    // are not built up yet after a pan move (Hl2Spectrum::unsettledBins), as
    // [lo, hi) fftshifted; lo == hi when all are settled. Any thread.
    [[nodiscard]] std::pair<int, int> unsettledBins() const noexcept
    {
        const std::uint64_t v = m_unsettled.load(std::memory_order_relaxed);
        return {static_cast<int>(v >> 32), static_cast<int>(v & 0xffffffffu)};
    }
    // What the installed spectrum is actually running, for tests. DSP thread.
    [[nodiscard]] double spectrumAverageMsApplied() const noexcept
    {
        return m_spectrum ? m_spectrum->averageTimeMs() : -1.0;
    }
    [[nodiscard]] bool spectrumLogAverageApplied() const noexcept
    {
        return m_spectrum && m_spectrum->logAverage();
    }

    // Impulse noise blankers, the HL2's only ones (no firmware DSP), so NB is
    // shown even with hasRadioSideDsp = false; at most one of the two runs. Runs
    // in WdspChannel::processIq() on the wire samples ahead of fexchange2, before
    // the bandpass smears the impulse. Audio path only: the panadapter shows
    // unblanked IQ (a Flex blanks both). `level` 0..100, larger is more
    // aggressive. Held outside Config because configure() replaces m_config; it
    // is re-applied after every rebuild.
    Q_INVOKABLE void setNoiseBlanker(WdspChannel::NoiseBlanker kind, int level,
                                     WdspChannel::NoiseBlankerFill fill);
    // Receive squelch; `level` is the slice model's 0..100. WdspChannel owns the
    // per-mode routing and re-applies it on setMode(). Held outside Config, like
    // the blanker, and re-applied by installChannel(). A change the channel
    // refuses (a control operation in flight) is marked pending and retried at
    // the top of each processIqBlock() until it is taken; see squelchPending().
    // `levelOffsetDb` refers the level map to the LNA:
    // Hl2DbReference::levelSquelchOffsetDb().
    Q_INVOKABLE void setSquelch(bool on, int level, double levelOffsetDb);
    [[nodiscard]] bool squelchPending() const noexcept { return m_squelchPending; }
    [[nodiscard]] bool squelchEnabled() const noexcept { return m_squelchOn; }
    [[nodiscard]] int squelchLevel() const noexcept { return m_squelchLevel; }
    [[nodiscard]] double squelchLevelOffsetDb() const noexcept { return m_squelchOffsetDb; }
    // What the channel last WROTE to WDSP (stage, run flags, threshold), or
    // nullopt before configure(). Forwarded, not mirrored, for the reason
    // channelConfig() gives below. The record itself is a by-value snapshot
    // safe from any thread; m_channel is not, so call this on this object's
    // thread.
    [[nodiscard]] std::optional<WdspChannel::AppliedSquelch> appliedSquelch() const
    {
        if (!m_channel)
            return std::nullopt;
        return m_channel->appliedSquelch();
    }

    // What the operator ASKED for. Survives configure() and is what a rebuild
    // re-applies.
    [[nodiscard]] bool noiseBlankerEnabled() const
    {
        return m_nbKind != WdspChannel::NoiseBlanker::Off;
    }
    [[nodiscard]] WdspChannel::NoiseBlanker noiseBlankerKind() const { return m_nbKind; }
    [[nodiscard]] int noiseBlankerLevel() const { return m_nbLevel; }
    [[nodiscard]] WdspChannel::NoiseBlankerFill noiseBlankerFill() const
    {
        return m_nbFill;
    }
    // What the WDSP stage actually applied: the request crosses a queued
    // connection and WdspChannel can refuse it. Atomic (relaxed) because
    // Hl2Backend reads these from the GUI thread for `hl2 nb.get`.
    [[nodiscard]] bool appliedNoiseBlankerEnabled() const
    {
        return appliedNoiseBlankerKind() != WdspChannel::NoiseBlanker::Off;
    }
    [[nodiscard]] WdspChannel::NoiseBlanker appliedNoiseBlankerKind() const
    {
        return m_nbAppliedKind.load(std::memory_order_relaxed);
    }
    [[nodiscard]] int appliedNoiseBlankerLevel() const
    {
        return m_nbAppliedLevel.load(std::memory_order_relaxed);
    }
    [[nodiscard]] WdspChannel::NoiseBlankerFill appliedNoiseBlankerFill() const
    {
        return m_nbAppliedFill.load(std::memory_order_relaxed);
    }

    // AGC-off level and CW APF: held outside Config (configure() replaces it)
    // and re-applied by installChannel(), pushed only when canPushToChannel().
    //
    // AGC-off level 0..100 -> WDSP fixed gain: 10 + 0.6 * (level - 10) dB, so
    // the default level 10 is exactly WDSP's 10 dB channel default, and the
    // slope matches the AGC-T threshold's 0.6 dB/unit. Not referred to the LNA
    // gain: with AGC off the operator rides RF gain against overload.
    static constexpr double kAgcFixedGainDbPerUnit = 0.6;
    static constexpr int kDefaultAgcOffLevel = 10;           // SliceModel::m_agcOffLevel
    static constexpr double kDefaultAgcFixedGainDb = 10.0;   // WdspChannel::Config
    [[nodiscard]] static double agcFixedGainDbForOffLevel(int level) noexcept
    {
        return kDefaultAgcFixedGainDb
               + static_cast<double>(std::clamp(level, 0, 100) - kDefaultAgcOffLevel)
                     * kAgcFixedGainDbPerUnit;
    }
    // WDSP applies the fixed gain only in AGC mode 0 (wcpAGC.c xwcpagc), so
    // this is safe in any mode and audible exactly when AGC is Off.
    Q_INVOKABLE void setAgcOffLevel(int level);
    [[nodiscard]] int agcOffLevel() const noexcept { return m_agcOffLevel; }

    // APF level 0..100 -> the peak's bandwidth (the UI labels it "APF
    // bandwidth", higher = narrower): 200 Hz at 0 halving every 50 units, so
    // the default 50 is RXA.c's own 100 Hz. Gain stays at RXA.c's linear 2.0,
    // so the slider changes selectivity, not loudness.
    static constexpr double kApfWidestBandwidthHz = 200.0;
    static constexpr double kApfGain = 2.0;          // RXA.c create_apfshadow
    static constexpr int kDefaultApfLevel = 50;      // SliceModel::m_apfLevel
    [[nodiscard]] static double apfBandwidthHzForLevel(int level) noexcept
    {
        const double units = static_cast<double>(std::clamp(level, 0, 100));
        return kApfWidestBandwidthHz * std::pow(2.0, -units / 50.0);
    }
    [[nodiscard]] static constexpr bool isCwMode(WdspChannel::Mode mode) noexcept
    {
        return mode == WdspChannel::Mode::Cwl || mode == WdspChannel::Mode::Cwu;
    }
    // centerHz is the CW pitch in audio Hz (the backend owns it). The stage
    // runs only in CWL/CWU; the request is held through other modes and
    // setMode() re-evaluates it.
    Q_INVOKABLE void setApf(bool on, int level, double centerHz);
    [[nodiscard]] bool apfRequested() const noexcept { return m_apfOn; }
    [[nodiscard]] int apfLevel() const noexcept { return m_apfLevel; }
    [[nodiscard]] double apfCenterHz() const noexcept { return m_apfCenterHz; }
    [[nodiscard]] bool apfInCircuit() const noexcept
    {
        return m_apfOn && isCwMode(m_config.mode);
    }

    // Automatic notch filter (WDSP ANF). Level 0..100 -> the LMS adaptation
    // gain, 1e-5 * 100^(level/100): the default 50 is RXA.c's own 1e-4, and
    // each 50 units is ten times faster (WdspChannel's analog recipe uses the
    // same curve). The stage runs only in the voice modes (LSB/USB/DSB/AM/
    // SAM), where the slice's ANF button is offered; the request is held
    // through the others and setMode() re-evaluates it.
    static constexpr int kDefaultAnfLevel = 50;      // SliceModel::m_anfLevel
    [[nodiscard]] static double anfGainForLevel(int level) noexcept
    {
        return 0.00001 * std::pow(100.0, std::clamp(level, 0, 100) / 100.0);
    }
    [[nodiscard]] static constexpr bool isAnfMode(WdspChannel::Mode mode) noexcept
    {
        return mode == WdspChannel::Mode::Lsb || mode == WdspChannel::Mode::Usb
            || mode == WdspChannel::Mode::Dsb || mode == WdspChannel::Mode::Am
            || mode == WdspChannel::Mode::Sam;
    }
    Q_INVOKABLE void setAnf(bool on, int level);
    // ANAN fork build 587: WDSP's NR2 (EMNR) for this receiver, as Thetis
    // runs it (WdspChannel::setEmnr). Keys: on, gainMethod, npeMethod, ae,
    // position, post2Run, post2Factor, post2Nlevel, post2Taper, post2Rate.
    Q_INVOKABLE void setEmnr(const QVariantMap& settings);
    // ANAN fork build 1204: WDSP 2.11's NNR with a CW model for this receiver
    // (WdspChannel::setNnrCw). Keys: on, slot (2 Standard, 3 Premium),
    // maskFloor (dB). A sub receiver follows its main one.
    Q_INVOKABLE void setNnrCw(const QVariantMap& settings);
    // ANAN fork build 1230 (the FM applet): the receive side's FM options --
    // CTCSS tone squelch, the tone scan, the tone notch (WdspChannel::setFmTone)
    // and the detector's deviation. Keys: squelch, squelchHz, scan, notch,
    // notchHz, deviationHz. A sub receiver follows its main one.
    Q_INVOKABLE void setFmTone(const QVariantMap& settings);
    // The tone detector's last reading, for the FM applet (any thread).
    struct FmToneReading {
        bool valid = false;     // squelch or scan on, and read
        bool open = false;
        double frac = 0.0;
        double level = 0.0;
        double heardHz = 0.0;
    };
    [[nodiscard]] FmToneReading fmToneReading() const noexcept
    {
        FmToneReading r;
        r.valid = m_fmToneValid.load(std::memory_order_relaxed);
        r.open = m_fmToneOpen.load(std::memory_order_relaxed);
        r.frac = m_fmToneFrac.load(std::memory_order_relaxed);
        r.level = m_fmToneLevel.load(std::memory_order_relaxed);
        r.heardHz = m_fmToneHeard.load(std::memory_order_relaxed);
        return r;
    }

    // ANAN port: DRM. With an engine set, the channel's output -- in DRM mode
    // the band-pass-filtered I/Q around the slice frequency, since WDSP runs
    // no demodulator for DRM and the panel keeps I and Q -- goes to the DRM
    // decoder, and the decoder's audio replaces it. I/O thread only (call
    // through QMetaObject::invokeMethod); nullptr detaches.
    void setDrmEngine(std::shared_ptr<aether_drm::DrmEngine> engine);
    // ANAN fork build 441 (operator, 15.11): linear phase whatever the mode --
    // set by the backend while FreeDV decodes this receiver (USB / LSB with
    // the sub-mode's band). The minimum-phase mask spread the modem carriers'
    // group delay by 6..8 ms (RADE / 700E 650..2350: 2.9..9.0 ms over
    // 775..2225 Hz; 1600 3.3..11.6 ms; 700D 4.0..10.7 ms), past RADE's 4 ms
    // cyclic prefix -- the receive half of build 418.
    Q_INVOKABLE void setLinearPhaseWanted(bool on);
    [[nodiscard]] bool anfRequested() const noexcept { return m_anfOn; }
    [[nodiscard]] int anfLevel() const noexcept { return m_anfLevel; }
    [[nodiscard]] bool anfInCircuit() const noexcept
    {
        return m_anfOn && isAnfMode(m_config.mode);
    }

    // Post-DDC half of the ADC pairing (docs/HERMES.md §13 item 16;
    // Hl2AdcPairing.h). WDSP's RXA_ADC_PK in dB re wire full scale, not
    // calibrated to the antenna. adcmeter runs first in xrxa, after the shift
    // and input resampler, so it measures this one slice at
    // kWdspDspSampleRateHz before filtering, demod or AGC. Sampled on the DSP
    // thread after each processed block; atomic (relaxed) for the GUI-thread
    // healthSnapshot(). nullopt until a block has been processed.
    [[nodiscard]] std::optional<double> adcPeakDbfs() const
    {
        const float v = m_adcPeakDbfs.load(std::memory_order_relaxed);
        if (!std::isfinite(v)) {
            return std::nullopt;
        }
        return static_cast<double>(v);
    }
    // Raw steady_clock stamp of the adcPeakDbfs() reading. healthSnapshot()
    // ages it (kSliceStaleMs) and SliceSamplingGate compares it against its
    // resume request. Stored only on the unmuted path of processIqBlock(), so a
    // stamp later than the request proves the unmute was applied. 0 = never
    // processed.
    [[nodiscard]] std::int64_t adcPeakObservedAtNs() const noexcept
    {
        return m_adcPeakAtNs.load(std::memory_order_relaxed);
    }

    // Every processIq() outcome, counted since construction (WdspProcessTally.h).
    // `Underrun` is separate from the faults: it is normal while the async output
    // side fills. Monotonic across rebuilds, since a rebuild is when a fault is
    // most likely. Safe to call from the GUI thread.
    [[nodiscard]] WdspProcessTally::Counts processTally() const noexcept
    {
        return m_processTally.snapshot();
    }

    // Partial FFT windows discarded at a transport discontinuity (including
    // accepted rewinds and duplicates; empty windows don't count). Monotonic for
    // this object's lifetime, across configure(). Independent of droppedPackets.
    // Written on the I/O thread, read relaxed on the GUI thread.
    [[nodiscard]] quint64 spectrumGapDiscards() const noexcept
    {
        return m_spectrumGapDiscards.load(std::memory_order_relaxed);
    }
    // ANAN fork build 762: spectrum frames this chain has published, and gaps
    // it let through instead of discarding the window (see onSequenceGap()).
    // Monotonic; written on the I/O thread, read relaxed anywhere.
    [[nodiscard]] quint64 spectrumFramesOut() const noexcept
    {
        return m_spectrumFramesOut.load(std::memory_order_relaxed);
    }
    [[nodiscard]] quint64 spectrumGapsTolerated() const noexcept
    {
        return m_spectrumGapsTolerated.load(std::memory_order_relaxed);
    }

    // Manual notches. `index` is WDSP's positional handle; Hl2Backend maps stable
    // ids onto it. Centres are absolute RF Hz, so setNotchTuneFrequency() must
    // follow the NCO. The set is mirrored here because a rebuild destroys WDSP's
    // notch database.
    Q_INVOKABLE void addNotch(int index, double centerHz, double widthHz, bool active);
    Q_INVOKABLE void editNotch(int index, double centerHz, double widthHz, bool active);
    Q_INVOKABLE void removeNotch(int index);
    // Empty both the mirror and WDSP's database. This is what makes seeding
    // IDEMPOTENT: Hl2Backend::seedNotches() clears before it replays, so a
    // second seed against a chain that already holds the set replaces it
    // instead of appending a duplicate of every notch.
    Q_INVOKABLE void clearNotches();
    Q_INVOKABLE void setNotchesEnabled(bool on);
    Q_INVOKABLE void setNotchTuneFrequency(double tuneHz);

    // Mirror size, and WDSP's own count. These must agree — the positional
    // index map depends on it — so both are exposed for the test that pins it.
    [[nodiscard]] int notchCount() const;
    [[nodiscard]] int wdspNotchCount() const;
    // The RX filter length and notch-width floor the live channel is running
    // (0 without one). Read back from the channel, not from the policy, so a
    // test of the wiring cannot agree with itself.
    [[nodiscard]] int rxFilterTapsInForce() const;
    [[nodiscard]] double minimumNotchWidthInForceHz() const;
    // TEST ONLY: treat every filter-length change as refused, as setFilterTaps()
    // refuses one that loses beginControlOperation(). That race cannot be built
    // on one thread, and refusing at WdspChannel would refuse the notch too.
    void setRefuseFilterTapsChangesForTest(bool on) noexcept { m_refuseFilterTapsForTest = on; }

    // Mute the demodulator while transmitting. The spectrum keeps running on
    // real IQ, but the audio channel is clocked with silence so WDSP's buffers
    // never fill with our own transmission and drain it to the speakers at
    // unkey.
    Q_INVOKABLE void setAudioMuted(bool muted);
    // ANAN-100D port: AGC gain held while transmitting (full duplex).
    Q_INVOKABLE void setAgcTxHold(bool on);
    // ANAN fork build 881: this receiver stays audible on the transmission
    // (Auto Mute off for it): the radio-PTT blank (pressBlank) ends now.
    Q_INVOKABLE void endPressBlank();
    // ANAN-100D port: the radio's PTT status edge, called on this thread by
    // the I/O hook -- silence and AGC hold before the host keys.
    void pressBlank();
    // ANAN-100D port, unkey test: read from the GUI thread (atomics).
    // AGC gain of the last block (dB), and the peaks since the last take of
    // what the channel was fed (zeros while muted) and what it put out.
    float ananAgcGainDb() const noexcept { return m_ananAgcGainDb.load(std::memory_order_relaxed); }
    // ANAN-100D port: S-meter detector. Peak = WDSP RXA_S_PK, Thetis' default
    // "Signal" meter (console.cs current_meter_rx_mode = SIGNAL_STRENGTH):
    // the block's highest |IQ|^2, so the needle is up on the first block of a
    // signal; Average = RXA_S_AV, Thetis "Sig Avg" (a 100 ms power average).
    // Any thread; read by the DSP thread per reading.
    void setSMeterPeak(bool peak) noexcept { m_sMeterPeak.store(peak, std::memory_order_relaxed); }
    bool sMeterPeak() const noexcept { return m_sMeterPeak.load(std::memory_order_relaxed); }
    float ananTakeInPeak() noexcept { return m_ananInPeak.exchange(0.0f, std::memory_order_relaxed); }
    float ananTakeOutPeak() noexcept { return m_ananOutPeak.exchange(0.0f, std::memory_order_relaxed); }
    // The applied mute state, not the request: Hl2Backend posts setAudioMuted()
    // across threads, so its own m_rxAudioMuted is only a request (#5497). Read
    // on the DSP thread, where setAudioMuted() runs.
    [[nodiscard]] bool isAudioMuted() const noexcept { return m_audioMuted; }
    [[nodiscard]] bool isConfigured() const noexcept { return m_channel != nullptr; }

    // What the WDSP channel was actually OPENED WITH, for the read-back verb.
    //
    // Forwarded from WdspChannel rather than mirrored here, for the same reason
    // appliedNoiseBlankerEnabled() reads the applied value: a read-back that
    // returned this class's own copy of the request would be certifying its own
    // input. Null when no channel exists, which the caller must report as
    // "not configured" rather than as zeros.
    [[nodiscard]] const WdspChannel::Config* channelConfig() const noexcept
    {
        return m_channel ? &m_channel->config() : nullptr;
    }
    // Test only: forwards WdspChannel::refuseControlOperationsForTest() to the
    // current channel, so the squelch retry path can be driven offline.
    void refuseChannelControlForTest(unsigned count) noexcept
    {
        if (m_channel)
            m_channel->refuseControlOperationsForTest(count);
    }
    [[nodiscard]] std::size_t channelOutputBlockSize() const noexcept
    {
        return m_channel ? m_channel->outputBlockSize() : 0;
    }

    // The WDSP channel id this chain was actually given, or -1 before configure().
    //
    // Ids come from a PROCESS-WIDE pool of 32 shared with the transmit chain and
    // every other backend, so this is whatever was free — NOT the receiver's own
    // index, and not stable across a reconnect. Hl2Backend records it in the
    // index-space map (Hl2Receivers.h) precisely so nothing has to derive it.
    [[nodiscard]] int wdspChannelId() const noexcept
    {
        return m_channel ? m_channel->channelId() : -1;
    }

    // Demodulated-audio DC blocker, one pole per channel. WDSP's AM/SAM
    // detector (amd.c) emits sqrt(I^2 + Q^2), so the carrier arrives as a DC
    // pedestal; `levelfade` holds it rather than removing it, and the symmetric
    // AM passband puts 0 Hz mid-band. It runs on WdspChannel's output, so wcpAGC
    // inside RXA still rides the pedestal. Applied to every mode (a no-op on
    // zero-mean audio). A future WDSP RX consumer should move this into
    // WdspChannel. Public for hl2_am_dcblock_test.
    struct DcBlocker {
        float r = 0.0f;    // pole radius, set by configure(); <= 0 bypasses
        float x1 = 0.0f;
        float y1 = 0.0f;

        [[nodiscard]] float process(float x) noexcept
        {
            // Bypass rather than filter when unconfigured. `y = x - x1 + r*y1`
            // at r = 0 is a DIFFERENTIATOR, not a passthrough, so a missed
            // configure() would otherwise gut the low end of the audio.
            if (!(r > 0.0f))
                return x;
            float y = x - x1 + r * y1;
            // Flush to zero. During silence y1 decays geometrically toward
            // denormal, and denormal arithmetic is punitively slow on x86.
            if (!(std::fabs(y) > 1e-20f))
                y = 0.0f;
            x1 = x;
            y1 = y;
            return y;
        }

        void reset() noexcept { x1 = 0.0f; y1 = 0.0f; }
    };

    // -3 dB corner, Hz. Well below the 100 Hz that even a wide AM passband
    // carries as audio, and far below the CW pitch, so it removes the pedestal
    // without touching program material.
    static constexpr double kDcBlockerCornerHz = 20.0;

    // Pole radius placing DcBlocker's -3 dB corner at `cornerHz`. Split out of
    // configure() so the corner can be asserted at more than one audio rate:
    // hardcoding the pole for one rate leaves the filter working and the corner
    // silently wrong, which no end-to-end DC measurement notices.
    [[nodiscard]] static float dcBlockerPole(double cornerHz,
                                             double sampleRateHz) noexcept
    {
        return static_cast<float>(
            std::exp(-2.0 * std::numbers::pi * cornerHz / sampleRateHz));
    }

public slots:
    // Feed one IQ block (normalized complex<float>). Emits spectrumReady per FFT
    // frame and audioReady/meterUpdate per completed WdspChannel block.
    // display = false (ANAN fork build 466): the block is silence standing in
    // for a receiver whose DDC PureSignal holds -- demodulated (the audio
    // stays clocked), but no spectrum, waterfall or FTX samples: the
    // panadapter stands still until the receiver is given back.
    void processIqBlock(const std::vector<std::complex<float>>& iq, bool display = true);

    // An EP6 sequence gap precedes the next block. Called by DirectConnection on
    // this object's I/O thread. Discards the partial panadapter frame so no FFT
    // spans the discontinuity (see Hl2Spectrum::reset()). The audio path is left
    // alone: dropping buffered samples would lengthen the hole, and resetting
    // WDSP would restart filter and AGC state on one lost datagram.
    void onSequenceGap();

signals:
    void audioReady(const std::vector<float>& stereoPcm);   // interleaved L,R
    // Build 513: the sub receiver's audio, interleaved L,R -- one block of
    // exactly audioReady's length, emitted just BEFORE each audioReady block
    // (what the sub receiver has not produced yet is silence), so a mixer
    // that queues it finds it there when this receiver's block arrives.
    void subAudioReady(const std::vector<float>& stereoPcm);
    // DC-centred dBFS: averaged (panadapter) and the same frame unaveraged
    // (waterfall, ANAN-100D port).
    void spectrumReady(const std::vector<float>& binsDbfs,
                       const std::vector<float>& rawBinsDbfs);
    void meterUpdate(float dbfs);                           // audio-RMS S-meter
    // Build 590: the NR2 (WDSP EMNR) gain, 0..1, at the S-meter's rate while
    // NR2 runs, for the NR GAIN strip.
    void nr2GainUpdate(float gain);
    // Build 592: this receiver's output is held (an over and its guard) --
    // emitted on each change, ahead of the block it applies to. The
    // per-receiver NNR / DFNR (Hl2AudioMixer) stop taking audio meanwhile.
    void audioHoldChanged(bool held);
    // Build 472: the SPLIT receiver's S-meter (its own channel, same detector).
    void subMeterUpdate(float dbfs);

private:
    // Build 470: the SPLIT receiver (setSubReceiver).
    void startSubBuild();
    std::unique_ptr<Hl2RxDsp> m_sub;
    bool m_isSubDsp = false;   // build 613: this is a SPLIT sub receiver
    std::vector<float> m_subPcm;   // its stereo audio not yet sent on
    std::vector<float> m_subOut;   // build 513: the block subAudioReady carries
    double m_subShiftHz = 0.0;
    double m_subAgcTop = std::numeric_limits<double>::quiet_NaN();   // build 489
    // Build 527: the channel and the shift setShift() last gave it, so the
    // same shift is not sent twice (a new channel always gets its own).
    const WdspChannel* m_shiftPushedChannel = nullptr;
    double m_shiftPushedHz = 0.0;
    std::uint64_t m_subGeneration = 0;
    // Pushes rxMinimumPhaseFor(m_config.mode) to the live channel. Only
    // called where the control verbs may reach it (setMode, installChannel).
    void applyMinimumPhaseForMode();
    bool m_linearWanted = false;   // build 441: setLinearPhaseWanted
    // Pushes rxFilterTapsFor(mode, passband, notchCount) to the live channel;
    // notchCount is passed so addNotch() can raise for the notch it is about to
    // add. hysteresisFromTaps (> 0) is the length the hysteresis is measured
    // from, for a fresh channel replacing one; 0 means the length in force.
    // Returns whether the wanted length is in force afterwards.
    bool applyFilterTaps(int notchCount, int hysteresisFromTaps = 0);
    // Build 1065: the Radio Setup -> Filters lengths (0 = the policy).
    inline static std::atomic<int> s_operatorVoiceTaps{0};
    inline static std::atomic<int> s_operatorCwTaps{0};
    // One attempt to put the squelch request on the channel; marks it pending
    // on refusal. Caller has checked canPushToChannel().
    void pushSquelchToChannel();
    // Push the held APF request / AGC-off level at the live channel. Callers
    // check canPushToChannel() first. Refusals are logged and the request is
    // kept, so the next install re-applies it.
    void applyApf();
    void applyAnf();
    void applyEmnr();                        // build 587
    WdspChannel::EmnrSettings m_emnr;        // build 587: the operator's NR2
    void applyNnrCw();                       // build 1204
    bool m_nnrCwOn{false};                   // build 1204: the CW NNR wanted
    void applyFmTone();                      // build 1230
    WdspChannel::FmTone m_fmTone;            // build 1230: the FM applet's tone options
    double m_fmDeviationHz{5000.0};          // build 1230: the detector's deviation
    std::atomic<bool> m_fmToneValid{false};  // build 1230: the detector's last reading
    std::atomic<bool> m_fmToneOpen{false};
    std::atomic<double> m_fmToneFrac{0.0};
    std::atomic<double> m_fmToneLevel{0.0};
    std::atomic<double> m_fmToneHeard{0.0};
    int m_nnrCwSlot{2};
    double m_nnrCwFloorDb{-25.0};
    void applyAgcOffLevel();
    // True when the next panadapter frame may be computed. Stays true until one
    // actually completes, since a frame spans several EP6 blocks.
    bool spectrumFrameDue();

    // The shared install step: resize the scratch buffers, recompute the DC
    // blocker, re-apply everything Config does not carry (shift, the notch set,
    // the noise blanker, the blanker hold, the squelch, the AGC-off level, the
    // APF) and take ownership of the new channel/spectrum. configure() and
    // installRebuiltChannel() both end here so a second copy of that list
    // cannot drift and lose one of them.
    void installChannel(RebuildResult result);
    // Arm m_meterTap from the current geometry. One site for the arithmetic,
    // called on the mute's release edge and on a channel install so the two
    // cannot drift apart. DSP thread only.
    void armMeterSettle();

    // May a control verb push at m_channel now? False while a rebuild is
    // outstanding (see beginRebuild()). True inside installChannel() even then,
    // because the install's re-application goes through these same verbs.
    [[nodiscard]] bool canPushToChannel() const noexcept
    {
        return m_channel && (m_installing || m_rebuildsInFlight == 0);
    }
    int m_rebuildsInFlight = 0;
    bool m_installing = false;

    std::unique_ptr<WdspChannel> m_channel;
    std::unique_ptr<Hl2Spectrum> m_spectrum;
    double m_shiftHz = 0.0;   // current slice offset from the NCO, Hz
    // The operator's panadapter averaging; see setSpectrumAverageMs().
    int m_spectrumAverageMs = 0;
    bool m_spectrumLogAverage = false;
    // Noise-blanker state, kept out of m_config so configure() cannot clear it.
    // m_nbKind/m_nbLevel/m_nbFill are the REQUEST; m_nbApplied* are what the
    // WDSP stage took. They diverge exactly when something went wrong, which is
    // the whole reason the bridge readback reports the applied set.
    WdspChannel::NoiseBlanker m_nbKind = WdspChannel::NoiseBlanker::Off;
    int  m_nbLevel = 50;      // 0..100, the slice model's units
    // Squelch request — see setSquelch(). Defaults mirror SliceModel's.
    bool m_squelchOn = false;
    int  m_squelchLevel = 20;
    double m_squelchOffsetDb = 0.0;
    // True while the channel has refused the current request; see setSquelch().
    bool m_squelchPending = false;
    // ANAN port (build 208): the passband is designed on a thread of its
    // own, as Thetis designs it on its GUI thread, never on this one. Each
    // edit re-designs the RXA bandpass and NBP filters (8192 taps, minimum
    // phase: ~14 ms); done here (the thread that runs WDSP, the spectrum and
    // the radio's speaker audio) a filter drag stalled all three. setFilter()
    // only hands the newest edges to filterWorkerLoop(), which applies them
    // with WdspChannel::setFilterLive() (WDSP swaps the new masks in under its
    // own lock; processIq() keeps running on the old ones meanwhile). Edges
    // that arrive during a design replace the waiting ones: a drag costs one
    // design at a time, ending on its last position.
    void filterWorkerLoop();
    std::thread m_filterThread;
    std::mutex m_filterMutex;              // the fields below
    std::condition_variable m_filterCv;
    bool m_filterQuit = false;
    bool m_filterPending = false;
    double m_filterWantLo = 0.0;
    double m_filterWantHi = 0.0;
    // Held by the worker while it uses m_channel, and by this thread while it
    // replaces or destroys m_channel.
    std::mutex m_channelLifeMutex;
    WdspChannel::NoiseBlankerFill m_nbFill = WdspChannel::NoiseBlankerFill::Zero;
    std::atomic<WdspChannel::NoiseBlanker> m_nbAppliedKind
        {WdspChannel::NoiseBlanker::Off};
    std::atomic<int>  m_nbAppliedLevel {50};
    std::atomic<WdspChannel::NoiseBlankerFill> m_nbAppliedFill
        {WdspChannel::NoiseBlankerFill::Zero};
    // AGC-off level and APF, kept out of m_config for the same reason; see
    // setAgcOffLevel()/setApf(). Requests, in the slice model's units.
    int m_agcOffLevel = kDefaultAgcOffLevel;
    bool m_apfOn = false;
    int m_apfLevel = kDefaultApfLevel;
    double m_apfCenterHz = 600.0;
    bool m_anfOn = false;
    int m_anfLevel = kDefaultAnfLevel;
    // Latest RXA_ADC_PK and when it was taken; see adcPeakDbfs() above. NaN and
    // 0 are the "never observed" sentinels, which is why neither is a value the
    // accessors can return. A steady_clock stamp rather than a QElapsedTimer
    // because a QElapsedTimer's members are not atomic and this is read from
    // another thread.
    std::atomic<float> m_adcPeakDbfs {std::numeric_limits<float>::quiet_NaN()};
    std::atomic<float> m_ananAgcGainDb {0.0f};
    // ANAN-100D port: the AGC level per block, ~0.7 s back, so the hold at
    // the key edge can return to the level from before the over.
    std::array<double, 128> m_agcVoltsRing{};
    std::size_t m_agcVoltsPos{0};
    bool m_agcTxHeld{false};
    // Build 592: NR2 frozen from key-down until the guard has EMNR's own
    // delay left (WDSP patch 30); the output hold last published.
    bool m_emnrFrozen{false};
    int m_audioHeldSent{-1};   // -1: not yet (the first block says it)
    void setEmnrFrozen(bool frozen);
    bool m_hostHold{false}, m_pressHold{false};
    int m_pressBlankFrames{0};
    double m_preOverAgcVolts{0.0};
    int m_specRestoreSamples{0};
    static constexpr int kNcoMoveSettleMs = 12;
    int m_specSkipSamples{0};      // build 209: IQ not fed to the spectrum after an NCO move
    // Build 551: the last frame, moved onto the new axis, is published again
    // at the frame rate while the window refills after an NCO move (see
    // ncoMoved()). m_heldBins / m_heldRaw: that frame; m_heldLastMs: when it
    // was last published, on m_heldClock (-1: not yet).
    bool m_specHeld{false};
    std::vector<float> m_heldBins;
    std::vector<float> m_heldRaw;
    QElapsedTimer m_heldClock;
    qint64 m_heldLastMs{-1};
    void publishHeldSpectrum();
    int m_dipFrames{0};            // build 209: output frames left in the NCO-move dip
    int m_dipTotalFrames{0};
    double m_preOverSMeterDb{-400.0};
    bool m_restorePending{false};
    std::array<double, 32> m_smRing{};   // S-meter readings (~47/s), before an over
    std::size_t m_smPos{0};
    void applyAgcHold();
    int m_outMuteFrames{0};   // output frames still silenced after the over
    // ANAN fork build 583 (operator, 21.11: "estimate the guard interval at
    // the change to receive and set the least possible, growing with a notch
    // or heavier processing"). Counted from the unkey (the AGC hold's
    // release, setAgcTxHold(false)), not from the host's unmute: the time the
    // host's mute already held is credited. overTailMs() =
    //   the RX chain's delay -- (taps - 1) / 2 at 48 kHz for each bandpass
    //   running (nbp0 always; bp1 too with ANF, AM, SAM, FM), the AGC's
    //   look-ahead (4 x 1 ms attack) and one input block --
    //   + kOverInputTailMs: our own transmitter in the IQ after the unkey
    //     (log 31.10 18:17: clean from the first 20 ms)
    //   + kOverMarginMs.
    // 2048 taps, 192 kHz, nothing else: 81 ms from the unkey (the host's
    // 70 ms hold + 11 ms); notch + ANF: 145 ms. Was a fixed 200 ms after the
    // host's unmute (270 ms from the unkey).
    // ANAN fork build 601 (operator, 21.11: "follow Thetis here; our delay
    // may be at most 50 % longer"). Thetis stops and flushes the receiver for
    // the over and starts it again at the unkey: nothing of the over is left
    // in its filters. Here the receiver runs through the over, so at the
    // unkey the IQ tail of the over (kOverInputTailMs: log 21.11 22:12, the
    // DSP input back at the band level in the 25..50 ms row; 31.10 18:17:
    // clean from the first 20 ms) is fed as zeros, at least
    // kOverFlushQueueBlocks blocks so the blocks of the over still queued in
    // WDSP's exchange (DSP_MULT = 2) are processed first; then the filters
    // are emptied (WDSP patch 31) and the real IQ goes in. The output stays
    // muted for that, the queue's blocks, the AGC look-ahead and
    // kOverMarginMs -- no longer the filters' length plus 30 ms (81 ms with
    // 2048 taps at 192 kHz, 145 ms with notch + ANF; now ~48 ms).
    static constexpr double kOverInputTailMs = 25.0;
    static constexpr int kOverFlushQueueBlocks = 2;
    static constexpr int kOverFlushMaxRetries = 20;
    static constexpr double kOverMarginMs = 5.0;
    static constexpr double kOverMinAfterUnmuteMs = 5.0;
    [[nodiscard]] double overTailMs() const;
    [[nodiscard]] double overBlankMs() const;     // build 601: the blanked IQ
    [[nodiscard]] double overFilterTailMs() const; // the filters' length (no flush)
    int m_overBlankInFrames{0};    // build 601: input samples still fed as zeros
    bool m_overFlushPending{false};
    int m_overFlushRetries{0};
    // ANAN fork build 616 (operator, 22.11: "markers, so we do not wait for
    // what we need not wait for"). The 615 profiles (log 12:18): the IQ is
    // back at the band level from the first block after the unkey, only
    // 1..2 blocks a few dB high; the WDSP output holds the over for ~7 blocks
    // (its pipeline), then the blanked zeros arrive as a drop of >= 25 dB.
    // So the guard follows what happens instead of fixed times:
    //  - the blank ends with the first block, after the exchange queue's
    //    kOverFlushQueueBlocks, whose IQ peak is within kOverIqCleanRatio of
    //    the band level before the over (m_preOverIqPk); at the latest after
    //    overBlankMs() as before;
    //  - the output mute ends when the blanked zeros reach the output (the
    //    over has left the pipeline: a block kOverOutDropRatio below the
    //    loudest held block and below kOverOutDropAbs) and the flush is
    //    done; at the latest after
    //    overTailMs() as before. NR2's own delay is added as before.
    static constexpr float kOverIqCleanRatio = 2.0f;    // +6 dB
    static constexpr float kOverOutDropRatio = 0.1f;    // -20 dB (615: drops of 22..37 dB)
    static constexpr float kOverOutDropAbs = 0.0316f;   // -30 dBFS
    float m_iqPkEma{0.0f};          // band level: IQ block peak, EMA ~100 ms
    float m_preOverIqPk{0.0f};      // ... frozen at the over's start
    int m_overBlankedFrames{0};     // input frames blanked since the unkey
    bool m_overWatch{false};        // the unkey's guard is running
    float m_overOutPkMax{0.0f};     // loudest output block held since the unkey
    bool m_overDropSeen{false};     // the blanked zeros reached the output
    // ANAN fork build 1038: the fade-out of the receive audio at the host's
    // key-down (see processIq's output mute).
    // Build 1039 (operator: "too long, it must be the same as at the change
    // to receive"): 5 ms. The resume fade-in is 10 ms; a decay is heard
    // longer than a rise of the same length (the ear's forward masking).
    static constexpr int kKeyFadeMs = 5;
    bool m_outWasInOver{false};
    bool m_keyFadeActive{false};
    std::size_t m_keyFadeDone{0};
    std::size_t m_keyFadeTotal{1};
    float m_lastOpenOutPk{0.0f};    // the output's peak, last block before the over
    double m_lastOverTailMs{-1.0};
    std::atomic<bool> m_sMeterPeak {true};
    std::atomic<std::uint64_t> m_unsettled {0};   // build 335: see unsettledBins()
    std::atomic<float> m_ananInPeak {0.0f};
    std::atomic<float> m_ananOutPeak {0.0f};
    std::atomic<std::int64_t> m_adcPeakAtNs {0};
    // See spectrumGapDiscards(). Written on the I/O thread by onSequenceGap(),
    // read from the GUI thread by Hl2Backend::healthSnapshot().
    std::atomic<quint64> m_spectrumGapDiscards {0};
    std::atomic<quint64> m_spectrumFramesOut {0};       // build 762
    std::atomic<quint64> m_spectrumGapsTolerated {0};   // build 762
    int m_gapResetsSinceFrame = 0;                      // build 762, I/O thread
    Config m_config;
    bool m_binaural = false;   // build 307
    bool m_geqOn = false;                       // build 717
    std::array<double, 8> m_geqDb{};            // build 717

    // Notch set, mirrored so reconfigure() can replay it — see the note on
    // addNotch(). Index in this vector IS the WDSP notch index; keeping them
    // identical is the entire trick, and it works because every mutation here
    // performs the same insert/erase WDSP performs.
    struct Notch {
        double centerHz = 0.0;
        double widthHz = 0.0;
        bool active = true;
        bool dirty = false;   // build 1238: an edit the channel has not had yet
    };
    std::vector<Notch> m_notches;
    bool m_refuseFilterTapsForTest = false;
    bool m_notchesEnabled = true;
    double m_notchTuneHz = 0.0;
    // ANAN fork build 1238 (operator, 01.01: bring TNF back and make it work;
    // on 30.10 adding one "hung the radio's control"). With a notch in the
    // passband every tune step and every step of a dragged notch redesigns the
    // 4096-tap multi-bandpass filter under the setup lock -- one design per
    // queued call, per receiver, the queue growing faster than it drains (the
    // build 527 pattern). Both now land in the mirror at once and reach WDSP
    // at most every kNotchApplyMs, the latest value only.
    static constexpr int kNotchApplyMs = 40;
    void scheduleNotchApply();
    void applyPendingNotches();
    QTimer* m_notchTimer = nullptr;
    bool m_notchTuneDirty = false;

    // Per-outcome counters for m_channel->processIq(); see processTally().
    // Written on the DSP thread in processIqBlock(), read from the GUI thread.
    WdspProcessTally m_processTally;

    bool m_audioMuted = false;
    // The S-meter tap's gate — the settle window after the channel starts
    // being fed real IQ again, and the read cadence — see the settle note in
    // processIqBlock() and WdspSMeter.h. Armed on the mute's release edge and
    // on a channel swap, ticked once per block that WDSP actually completes,
    // and only on the unmuted path, so it measures the same clock the meter
    // itself integrates on. DSP thread only, like m_audioMuted.
    WdspSMeterTap m_meterTap;
    // Panadapter frame-rate cap. 0 = uncapped. m_spectrumClock is started on
    // the first block and only read/written on the DSP thread.
    int m_spectrumIntervalMs = 0;
    QElapsedTimer m_spectrumClock;
    qint64 m_lastSpectrumMs = 0;
    std::vector<std::complex<float>> m_iqBuffer;   // IQ awaiting a full DSP block
    // Wire IQ conjugated into the analytic convention, for the SPECTRUM only —
    // the demodulator takes the raw wire. A member rather than a local: this
    // runs per IQ block on the I/O thread.
    std::vector<std::complex<float>> m_conjugated;
    ftx::FtxIqTap m_ftxTap;   // build 391: the FTX decoders' I/Q (I/O thread)
    std::vector<float> m_i, m_q;                    // deinterleaved input scratch
    std::vector<float> m_left, m_right;             // WdspChannel output scratch
    // Applied to m_left/m_right on the way into m_stereo. See DcBlocker above
    // for why AM/SAM need it, and for what it deliberately does not fix.
    DcBlocker m_dcBlockL, m_dcBlockR;
    std::vector<float> m_stereo;                    // interleaved audio out
    std::shared_ptr<aether_drm::DrmEngine> m_drm;   // setDrmEngine()
    bool m_drmPrimed = false;                       // decoded audio buffered enough
    void applyDrm(std::size_t frames);
    std::vector<float> m_bins;                      // spectrum scratch
};

}  // namespace AetherSDR::hl2
