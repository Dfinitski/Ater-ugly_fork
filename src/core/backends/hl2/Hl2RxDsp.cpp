#include "core/backends/hl2/Hl2RxDsp.h"

#include "core/backends/hl2/Hl2AdcPairing.h"
#include "core/backends/anan/AnanLatencyMarks.h"
#include "aether/DrmEngine.h"

#include <QLoggingCategory>
#include <QMetaType>
#include <QPointer>
#include <QTimer>   // build 1238

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <thread>

Q_LOGGING_CATEGORY(lcHl2RxDsp, "aether.hl2.rxdsp")

namespace AetherSDR::hl2 {

namespace {

// WdspChannel refuses a length that is not a whole number of DSP blocks
// (filterTapsArePartitionable). Every length the policy picks is a power of
// two, as is every block Hl2RxDsp builds, so doubling reaches a legal one; at
// the HL2's rates the block is at most 1024 and this never fires.
int tapsForBlock(int taps, std::size_t dspBlockSize)
{
    while (static_cast<std::size_t>(taps) < dspBlockSize && taps < Hl2RxDsp::kRxFilterTaps)
        taps *= 2;
    return taps;
}

} // namespace

Hl2RxDsp::Hl2RxDsp(QObject* parent) : QObject(parent)
{
    // Registered so audioReady/spectrumReady can cross a thread boundary once
    // this object is moved onto its own DSP thread (queued connections).
    qRegisterMetaType<std::vector<float>>("std::vector<float>");
    // Control verbs arrive here as queued invokeMethod calls from the GUI
    // thread; without this the Mode argument has no metatype and Qt drops the
    // call with only a warning.
    qRegisterMetaType<WdspChannel::Mode>("WdspChannel::Mode");
}

Hl2RxDsp::~Hl2RxDsp()
{
    // The filter worker first: it may be using m_channel (build 208).
    {
        std::lock_guard<std::mutex> lock(m_filterMutex);
        m_filterQuit = true;
    }
    m_filterCv.notify_one();
    if (m_filterThread.joinable())
        m_filterThread.join();
    // Stop the channel before destroying it: WdspChannel::close()'s blocking
    // stop-and-flush can only complete while fexchange* is being called, so an
    // unstopped channel burns WDSP's 100 ms timeout (docs/HERMES.md §13 item 9b).
    // Precondition: no block reaches processIq() after this, since every
    // destroying path has already left the sample fan-out. Stop, then clock,
    // then destroy is a use-after-free without WDSP patch 9 (#5628).
    // setRunning() refuses while a processIq() callback is in flight; that would
    // mean the I/O-thread deleteLater() ownership assumption broke, so warn.
    if (m_channel && !m_channel->setRunning(false)) {
        qCWarning(lcHl2RxDsp)
            << "could not stop the WDSP channel before destroying it: a "
               "processIq callback was in flight. Teardown will pay WDSP's "
               "100 ms stop-and-flush timeout.";
    }
}

bool Hl2RxDsp::configure(const Config& config, std::string* error)
{
    // Guard the rate/block inputs before the block-size division below. These
    // can come straight from a RadioConnectRequest params override, where a
    // missing or malformed "sampleRateHz" decodes to 0 (QVariant::toInt) — an
    // integer divide-by-zero in the dspBlockSize computation. Reject at the
    // boundary rather than crash or build a nonsensical WDSP channel.
    //
    // Repeated inside buildChannel() rather than relied on from here, because a
    // rate change reaches buildChannel() DIRECTLY and never routes through this
    // function — see the header comment on both.
    if (config.inputSampleRateHz <= 0 || config.audioSampleRateHz <= 0
        || config.dspBlockSize <= 0) {
        if (error) {
            *error = "Hl2RxDsp: input/audio sample rate and DSP block size "
                     "must all be positive";
        }
        return false;
    }

    m_config = config;

    // SYNCHRONOUS, on this object's own thread: build, then install. Identical
    // in effect to what this function did as one block before the split — the
    // split exists so a live rate change can put the two halves on DIFFERENT
    // threads and keep the old channel producing audio in between.
    RebuildResult result = buildChannel(config, m_nbKind, m_nbLevel, m_nbFill);
    if (!result.channel) {
        if (error)
            *error = result.error;
        return false;
    }
    installChannel(std::move(result));
    return true;
}

Hl2RxDsp::RebuildResult Hl2RxDsp::buildChannel(
    const Config& config, WdspChannel::NoiseBlanker noiseBlanker,
    int noiseBlankerLevel, WdspChannel::NoiseBlankerFill noiseBlankerFill)
{
    RebuildResult result;

    // Same guard as configure() — see its comment. Repeated because this is the
    // entry point a live rate change actually calls, from a thread that is not
    // the owning object's, where there is no m_config to fall back on.
    if (config.inputSampleRateHz <= 0 || config.audioSampleRateHz <= 0
        || config.dspBlockSize <= 0) {
        result.error = "Hl2RxDsp: input/audio sample rate and DSP block size "
                       "must all be positive";
        return result;
    }

    WdspChannel::Config wc;
    wc.direction = WdspChannel::Direction::Receive;
    wc.inputBlockSize = static_cast<std::size_t>(config.dspBlockSize);
    // dsp_size describes the same span of time as in_size, but at dsp_rate:
    //     dsp_insize = dsp_size * (in_rate / dsp_rate)   [WDSP channel.c]
    // so dsp_size = in_size * dsp_rate / in_rate makes WDSP consume exactly one
    // of our input blocks per DSP pass. At the HL2's 48 kHz default that is
    // 1024; at 192 kHz it is 256.
    wc.dspBlockSize = static_cast<std::size_t>(config.dspBlockSize) *
                      static_cast<std::size_t>(kWdspDspSampleRateHz) /
                      static_cast<std::size_t>(config.inputSampleRateHz);
    wc.inputSampleRate = config.inputSampleRateHz;   // RF/IF rate from the HL2
    // The WDSP DSP rate is 48 kHz and is NOT the audio rate. WDSP's RXA stages
    // are built around a 48 kHz internal rate, and both reference clients hold
    // it there regardless of what goes in or comes out: Thetis passes a literal
    // 48000 for dsp_rate with an independent ch_outrate (cmaster.c
    // create_rcvr), and pihpsdr passes 48000 for dsp_rate with the radio's own
    // sample_rate as input (receiver.c OpenChannel). Setting dsp_rate to the
    // 24 kHz audio rate ran WDSP's chain at half the rate it is designed for.
    wc.dspSampleRate = kWdspDspSampleRateHz;
    wc.outputSampleRate = config.audioSampleRateHz;  // 24 kHz for AudioEngine
    wc.mode = config.mode;
    wc.filterLowHz = config.filterLowHz;
    wc.filterHighHz = config.filterHighHz;
    wc.agcMode = config.agcMode;
    wc.maximumAgcGainDb = config.maximumAgcGainDb;
    wc.blockForOutput = config.blockForOutput;
    // Opened WITH the operator's blanker rather than switched on afterwards, so
    // the very first block through a rebuilt chain is already blanked and the
    // stage is not re-armed (and therefore briefly deaf to impulses) on a rate
    // change. Config deliberately does not carry the blanker — it survives a
    // rebuild in its own members — so it is passed in; see the header.
    wc.noiseBlanker = noiseBlanker;
    wc.noiseBlankerLevel = noiseBlankerLevel;
    wc.noiseBlankerFill = noiseBlankerFill;
    // Filter length. WDSP's default of 2048 is fine for a passband edge, but it
    // also sets the NARROWEST POSSIBLE NOTCH — min_notch_width is
    // 1600 / (nc/256) Hz at 48 kHz, so 2048 taps floors a notch at 200 Hz and
    // WDSP silently widens anything narrower rather than refusing it. A carrier
    // heterodyne wants ~50 Hz, which needs 8192. That is what pihpsdr runs
    // (receiver.c), and the cost is filter-delay, not CPU — a cost minimum
    // phase removes outside CW; see rxMinimumPhaseFor().
    // The length follows mode and passband (rxFilterTapsFor). A static build
    // does not know the notch set, so it opens for none; installChannel()
    // settles the length before it replays any notch.
    wc.filterTaps = tapsForBlock(   // build 1065: the operator's length, if set
        effectiveFilterTaps(config.mode, config.filterLowHz, config.filterHighHz, 0),
        wc.dspBlockSize);
    // Opened in the phase its mode wants (rxMinimumPhaseFor). installChannel()
    // re-applies the phase for the mode in force at the swap, and that is what
    // makes it CORRECT; this makes that re-apply a no-op in the usual case, so
    // a build does not open linear and then re-plan all six masks under the
    // process-global FFTW lock.
    wc.minimumPhase = rxMinimumPhaseFor(config.mode);
    wc.rxPanelGain = kRxPanelGain;

    auto channel = WdspChannel::create(wc, &result.error);
    if (!channel)
        return result;
    result.outputBlockSize = channel->outputBlockSize();
    result.built = config;
    result.builtNbKind = noiseBlanker;
    result.builtNbLevel = noiseBlankerLevel;
    result.builtNbFill = noiseBlankerFill;
    // Constructed HERE, not at install, because it plans an FFT and that is the
    // other half of what makes a rebuild slow. Hl2Spectrum's constructor takes
    // WdspChannel::fftwSetupLock() (see its own comment), which is the same
    // process-wide lock OpenChannel above runs under — so building this on a
    // background thread is serialised against every other FFTW planner user in
    // the process, including a concurrent connect on the I/O thread.
    // The IQ rate is what turns the averaging time into a blend weight.
    result.spectrum = std::make_unique<Hl2Spectrum>(
        config.fftSize, static_cast<double>(config.inputSampleRateHz));
    result.spectrum->setSlidingWindow(true);   // build 225
    result.channel = std::move(channel);
    return result;
}

void Hl2RxDsp::beginRebuild(const Config& config)
{
    ++m_rebuildsInFlight;
    // The OPERATOR-FACING half only. The geometry fields describe the channel
    // that is still running and still producing audio, and a build that fails
    // must leave this object describing the chain it really has — see the
    // header. installChannel() takes the geometry from what was actually built.
    m_config.mode = config.mode;
    m_config.filterLowHz = config.filterLowHz;
    m_config.filterHighHz = config.filterHighHz;
    m_config.agcMode = config.agcMode;
    m_config.maximumAgcGainDb = config.maximumAgcGainDb;
}

void Hl2RxDsp::abandonRebuild()
{
    if (m_rebuildsInFlight > 0)
        --m_rebuildsInFlight;
}

bool Hl2RxDsp::installRebuiltChannel(RebuildResult result)
{
    abandonRebuild();   // balance beginRebuild() whether or not the build worked
    if (!result.channel)
        return false;
    installChannel(std::move(result));
    return true;
}

void Hl2RxDsp::installChannel(RebuildResult result)
{
    // Re-opens the control verbs for the length of this function — see
    // canPushToChannel(). The re-application below IS those verbs.
    m_installing = true;
    struct InstallScope {
        bool& flag;
        ~InstallScope() { flag = false; }
    } scope {m_installing};

    const Config& config = result.built;
    // The geometry this object now HAS. Only updated here, on a successful
    // swap — see beginRebuild().
    m_config.inputSampleRateHz = config.inputSampleRateHz;
    m_config.audioSampleRateHz = config.audioSampleRateHz;
    m_config.dspBlockSize = config.dspBlockSize;
    m_config.fftSize = config.fftSize;
    m_config.blockForOutput = config.blockForOutput;

    // Stop the outgoing channel before destroying it, for the destructor's
    // reason: a rate change rebuilds every receiver (the DDC rate register is
    // radio-wide), so each unstopped close costs 100 ms (docs/HERMES.md §22.4).
    // After the build, never before: the old channel keeps audio flowing during
    // a background build, and a failed synchronous create() leaves it in place.
    // This runs on the DSP thread, so no block reaches it before destruction.
    const int outgoingFilterTaps = m_channel ? m_channel->config().filterTaps : 0;
    if (m_channel && !m_channel->setRunning(false)) {
        qCWarning(lcHl2RxDsp)
            << "could not stop the outgoing WDSP channel before the swap: a "
               "processIq callback was in flight. The rebuild will pay WDSP's "
               "100 ms stop-and-flush timeout.";
    }
    {
        // The filter worker may be designing on the outgoing channel.
        std::lock_guard<std::mutex> life(m_channelLifeMutex);
        m_channel = std::move(result.channel);
        m_shiftPushedChannel = nullptr;   // build 527: a new channel, nothing sent to it yet
    }
    m_spectrum = std::move(result.spectrum);
    // The operator's averaging, which the fresh spectrum does not know. A new
    // span is new geometry, so the average starts over (it was constructed
    // empty) — but at the operator's time constant, not at none.
    if (m_spectrum) {
        m_spectrum->setAverageTimeMs(static_cast<double>(m_spectrumAverageMs));
        m_spectrum->setLogAverage(m_spectrumLogAverage);
    }

    m_iqBuffer.clear();
    m_i.assign(static_cast<std::size_t>(config.dspBlockSize), 0.0f);
    m_q.assign(static_cast<std::size_t>(config.dspBlockSize), 0.0f);
    const std::size_t outN = result.outputBlockSize;
    m_left.assign(outN, 0.0f);
    m_right.assign(outN, 0.0f);
    m_stereo.assign(outN * 2, 0.0f);
    // DC blocker pole for the AUDIO rate — the blocker runs on WdspChannel's
    // output, not on its 48 kHz internal rate. Recomputed here so a rate change
    // keeps the same corner frequency instead of moving it.
    const float pole = dcBlockerPole(kDcBlockerCornerHz,
                                     static_cast<double>(config.audioSampleRateHz));
    m_dcBlockL.r = pole;
    m_dcBlockR.r = pole;
    m_dcBlockL.reset();
    m_dcBlockR.reset();
    // RE-APPLIED FROM m_config, not from what the build was handed. On the
    // asynchronous path the operator can have moved mode, passband or AGC while
    // the build ran; those updates reached m_config and were deliberately NOT
    // pushed at the old channel (beginRebuild()), so this is the point they
    // land. On the synchronous path m_config == config already and these are
    // the values the channel was just opened with.
    m_channel->setMode(m_config.mode);
    // The chain was BUILT for the mode of its Config; a mode change during a
    // background build lands in m_config instead, so the phase follows it here.
    applyMinimumPhaseForMode();
    m_channel->setFilter(m_config.filterLowHz, m_config.filterHighHz);
    m_channel->setAgc(m_config.agcMode, m_config.maximumAgcGainDb);
    m_channel->setBinaural(m_binaural);   // build 307
    m_channel->setGraphicEq(m_geqOn, m_geqDb);   // build 717
    // The squelch, AFTER setMode above so WdspChannel routes it to the stage
    // for the mode actually in force. A fresh channel opens with every
    // squelch stage off; without this a rate change would open the squelch
    // under a lit SQL button.
    pushSquelchToChannel();
    // Held outside Config, so re-applied after the mode (the APF depends on it).
    applyAgcOffLevel();
    applyApf();
    applyAnf();
    applyEmnr();   // build 587: a fresh channel opens with NR2 off
    applyNnrCw();  // build 1204: and with its NNR off
    applyFmTone(); // build 1230: and with the tone squelch off, 5 kHz deviation
    // A rebuild (rate change) creates a fresh channel; restore the operator's
    // current slice offset rather than silently snapping the slice to centre.
    if (m_shiftHz != 0.0)
        m_channel->setShift(m_shiftHz);
    // Same for the notch set. The database belongs to the channel, so a rebuild
    // destroys it — without this replay an operator's notches disappear on any
    // sample-rate change, which reads as the notch feature randomly failing.
    // Tune frequency FIRST: the centres are absolute, so a notch added before
    // the channel knows where it is tuned is placed against a tune frequency of
    // zero and rebuilt at a wildly wrong offset.
    m_channel->setNotchTuneFrequency(m_notchTuneHz);
    m_notchTuneDirty = false;   // build 1238
    // Replayed THROUGH addNotch() rather than straight at the channel, so the
    // rebuild lands under the same WDSP-first rule the live path uses: a notch
    // the fresh channel refuses drops out of the mirror too, instead of leaving
    // a phantom that every later index is measured from. It also stops at the
    // first refusal, because an index that skips one is an index that addresses
    // the wrong notch.
    // The filter length first, once for the set about to be replayed; this
    // also covers a mode or passband that moved during a background build, and
    // keeps the width hysteresis of the chain being replaced.
    applyFilterTaps(static_cast<int>(m_notches.size()), outgoingFilterTaps);
    std::vector<Notch> pending;
    pending.swap(m_notches);
    for (std::size_t index = 0; index < pending.size(); ++index) {
        const Notch& notch = pending[index];
        addNotch(static_cast<int>(index), notch.centerHz, notch.widthHz, notch.active);
    }
    m_channel->setNotchesEnabled(m_notchesEnabled);
    // The blanker's hold flag belongs to the channel, so a rebuild loses it.
    // Re-assert it, or a rate change made while transmitting comes back with
    // the blanker running on the mute path's silence.
    m_channel->setNoiseBlankerHold(false);   // the blanker always runs (duplex)
    // The channel was OPENED with the blanker buildChannel() was handed, so
    // that pair — not the current request — is what has definitively landed.
    m_nbAppliedKind.store(result.builtNbKind, std::memory_order_relaxed);
    m_nbAppliedLevel.store(result.builtNbLevel, std::memory_order_relaxed);
    m_nbAppliedFill.store(result.builtNbFill, std::memory_order_relaxed);
    // AND THEN THE CURRENT REQUEST, if the operator moved the NB button while a
    // background build was running. setNoiseBlanker() deliberately does not push
    // at the channel during a rebuild (it would block this thread on WDSP's
    // setup mutex), so without this the swap would come back with the blanker
    // the operator had a rebuild ago and the readback would agree with it.
    // Goes through setNoiseBlanker() so the refusal handling stays in one place.
    if (m_nbKind != result.builtNbKind || m_nbLevel != result.builtNbLevel
        || m_nbFill != result.builtNbFill)
        setNoiseBlanker(m_nbKind, m_nbLevel, m_nbFill);
    // The ADC-peak reading belongs to the channel that produced it. A rebuild
    // is a NEW channel at a possibly different rate, so carrying the old value
    // across would answer healthSnapshot() with a level measured through a
    // decimation chain that no longer exists. Back to "never observed" until a
    // block has gone through the chain that is actually running.
    m_adcPeakDbfs.store(std::numeric_limits<float>::quiet_NaN(),
                        std::memory_order_relaxed);
    m_adcPeakAtNs.store(0, std::memory_order_relaxed);
    // A fresh RXA's S-meter reads -400 dB until its average fills, so hold the
    // last good reading for the same settle as the mute's release edge. HL2
    // does not mute across a rate change (Hl2Backend's finishRateChange).
    armMeterSettle();
    // Build 470: the SPLIT receiver follows this receiver's new geometry
    // (rate, block size): built again for it.
    if (m_sub)
        startSubBuild();
}

void Hl2RxDsp::armMeterSettle()
{
    // WdspSMeter's window: three time constants of RXA.c's 0.100 s S-meter
    // average, counted in blocks. xmeter runs after xnbp, so in CW the
    // linear-phase filter's ~85 ms group delay (4096 samples at 48 kHz) still
    // feeds zeros; the remaining ~0.215 s leaves the first reading ~0.5 dB low
    // (pinned by hl2_adc_sampling_seam_test). The arm also sets the read cadence
    // to every inputRate/48k-th block, ~47 readings/s at any rate.
    m_meterTap.arm(m_config.inputSampleRateHz, m_config.dspBlockSize,
                   kWdspDspSampleRateHz);
}

void Hl2RxDsp::setNoiseBlanker(WdspChannel::NoiseBlanker kind, int level,
                               WdspChannel::NoiseBlankerFill fill)
{
    if (m_sub)   // build 470: the SPLIT receiver is a clone of this one
        m_sub->setNoiseBlanker(kind, level, fill);
    m_nbKind = kind;
    m_nbLevel = std::clamp(level, 0, 100);
    m_nbFill = fill;
    if (!canPushToChannel())
        return;   // no chain yet, or a rebuild holds the setup mutex; the
                  // request is held and the swap opens/re-applies with it
    // CHECKED, unlike a fire-and-forget setter, because WdspChannel refuses a
    // control operation that races another one and returns false rather than
    // blocking. Swallowing that would leave this object — and therefore the NB
    // button and the bridge readback — claiming a blanker the channel is not
    // running, which is the one failure this whole feature is built to avoid.
    if (!m_channel->setNoiseBlanker(m_nbKind, m_nbLevel, m_nbFill)) {
        qCWarning(lcHl2RxDsp) << "noise blanker kind" << static_cast<int>(m_nbKind)
                         << "level" << m_nbLevel << "fill" << static_cast<int>(m_nbFill)
                         << "refused by the channel; the request is "
                            "held and re-applied on the next configure()";
        return;
    }
    m_nbAppliedKind.store(m_nbKind, std::memory_order_relaxed);
    m_nbAppliedLevel.store(m_nbLevel, std::memory_order_relaxed);
    m_nbAppliedFill.store(m_nbFill, std::memory_order_relaxed);
}

void Hl2RxDsp::setSquelch(bool on, int level, double levelOffsetDb)
{
    if (m_sub)   // build 470: the SPLIT receiver is a clone of this one
        m_sub->setSquelch(on, level, levelOffsetDb);
    m_squelchOn = on;
    m_squelchLevel = std::clamp(level, 0, 100);
    // The channel refuses a non-finite offset, and pending means busy, so an
    // invalid one would retry every block. Keep the last good offset instead.
    if (std::isfinite(levelOffsetDb)) {
        m_squelchOffsetDb = levelOffsetDb;
    } else {
        qCWarning(lcHl2RxDsp) << "squelch level offset" << levelOffsetDb
                              << "is not finite; keeping" << m_squelchOffsetDb << "dB";
    }
    if (!canPushToChannel())
        return;   // held; installChannel() applies it at the swap
    pushSquelchToChannel();
}

void Hl2RxDsp::pushSquelchToChannel()
{
    if (m_channel->setSquelch(m_squelchOn, m_squelchLevel, m_squelchOffsetDb)) {
        m_squelchPending = false;
        return;
    }
    // Logged on the EDGE into pending only: the retry runs once per block, and
    // a refusal that persisted would otherwise log at the block rate.
    if (!m_squelchPending) {
        qCWarning(lcHl2RxDsp) << "squelch" << (m_squelchOn ? "on" : "off") << "level"
                              << m_squelchLevel << "refused by the channel; retrying "
                                 "on the next IQ block";
    }
    m_squelchPending = true;
}

void Hl2RxDsp::setMode(WdspChannel::Mode mode)
{
    if (m_sub)   // build 470: the SPLIT receiver is a clone of this one
        m_sub->setMode(mode);
    m_config.mode = mode;
    // DEFERRED, not lost, while a background rebuild is running: see
    // beginRebuild(). m_config still takes it and installChannel() re-applies
    // it at the swap.
    if (canPushToChannel()) {
        m_channel->setMode(mode);
        applyMinimumPhaseForMode();
        applyFilterTaps(static_cast<int>(m_notches.size()));
        // Entering or leaving CW switches the APF in or out of circuit; the
        // operator's request itself is untouched.
        applyApf();
        // Build 1230: into FM with the FM applet's deviation.
        if (mode == WdspChannel::Mode::Fm)
            applyFmTone();
        // Same for the ANF, which runs only in the voice modes.
        applyAnf();
    }
}

void Hl2RxDsp::setAgcOffLevel(int level)
{
    if (m_sub)   // build 470: the SPLIT receiver is a clone of this one
        m_sub->setAgcOffLevel(level);
    m_agcOffLevel = std::clamp(level, 0, 100);
    if (canPushToChannel())
        applyAgcOffLevel();
}

void Hl2RxDsp::applyAgcOffLevel()
{
    const double db = agcFixedGainDbForOffLevel(m_agcOffLevel);
    if (!m_channel->setAgcFixedGain(db)) {
        qCWarning(lcHl2RxDsp) << "AGC-off level" << m_agcOffLevel << "(" << db
                              << "dB ) refused by the channel; held and re-applied"
                                 " on the next configure()";
    }
}

void Hl2RxDsp::setApf(bool on, int level, double centerHz)
{
    if (m_sub)   // build 470: the SPLIT receiver is a clone of this one
        m_sub->setApf(on, level, centerHz);
    m_apfOn = on;
    m_apfLevel = std::clamp(level, 0, 100);
    // A pitch the channel would refuse keeps the last good centre rather than
    // poisoning the held request; Hl2Backend clamps the pitch to 100..6000 Hz.
    if (std::isfinite(centerHz) && centerHz > 0.0)
        m_apfCenterHz = centerHz;
    if (canPushToChannel())
        applyApf();
}

void Hl2RxDsp::applyApf()
{
    const bool run = apfInCircuit();
    if (!m_channel->setApf(run, m_apfCenterHz, apfBandwidthHzForLevel(m_apfLevel),
                           kApfGain)) {
        qCWarning(lcHl2RxDsp) << "APF" << (run ? "on" : "off") << "at" << m_apfCenterHz
                              << "Hz level" << m_apfLevel
                              << "refused by the channel; held and re-applied on"
                                 " the next configure()";
    }
}

void Hl2RxDsp::setLinearPhaseWanted(bool on)
{
    if (m_sub)   // build 470: the SPLIT receiver is a clone of this one
        m_sub->setLinearPhaseWanted(on);
    if (on == m_linearWanted)
        return;
    m_linearWanted = on;
    if (canPushToChannel())
        applyMinimumPhaseForMode();   // installChannel() re-applies it after a rebuild
}

void Hl2RxDsp::refreshFilterTaps()
{
    // Build 1065: Radio Setup -> Filters moved; the SPLIT receiver too.
    if (m_sub)
        m_sub->refreshFilterTaps();
    if (m_channel && canPushToChannel())
        applyFilterTaps(static_cast<int>(m_notches.size()));
}

void Hl2RxDsp::setDrmEngine(std::shared_ptr<aether_drm::DrmEngine> engine)
{
    m_drm = std::move(engine);
    m_drmPrimed = false;
}

void Hl2RxDsp::applyDrm(std::size_t frames)
{
    // In: the slice's filtered I/Q (L = I, R = Q). Out: decoded audio, after
    // ~0.8 s of it is buffered (Dream delivers audio in 400 ms super-frame
    // blocks); silence while it is not, and re-buffer after a gap.
    // Build 303 (operator, 11.11: "had to tick Flip Spectrum"). The chain
    // runs on the HPSDR wire, which puts a signal above the NCO at negative
    // frequency (the demodulators are set for it; the spectrum takes the
    // conjugate -- as the TCI I/Q tap since build 266). DRM's output is that
    // I/Q as is, so it went to Dream mirrored. Conjugated here: Flip Spectrum
    // off is the normal orientation.
    for (std::size_t k = 0; k < frames; ++k)
        m_stereo[2 * k + 1] = -m_stereo[2 * k + 1];
    m_drm->pushIq(m_stereo.data(), frames);
    const auto prime = static_cast<std::size_t>(m_config.audioSampleRateHz) * 8 / 10;
    if (!m_drmPrimed && m_drm->audioFramesAvailable() >= prime)
        m_drmPrimed = true;
    std::size_t got = 0;
    if (m_drmPrimed) {
        got = m_drm->pullAudio(m_stereo.data(), frames);
        if (got < frames)
            m_drmPrimed = false;
    }
    std::fill(m_stereo.begin() + static_cast<std::ptrdiff_t>(2 * got),
              m_stereo.begin() + static_cast<std::ptrdiff_t>(2 * frames), 0.0f);
}

void Hl2RxDsp::setAnf(bool on, int level)
{
    if (m_sub)   // build 470: the SPLIT receiver is a clone of this one
        m_sub->setAnf(on, level);
    m_anfOn = on;
    m_anfLevel = std::clamp(level, 0, 100);
    if (canPushToChannel())
        applyAnf();
}

void Hl2RxDsp::setEmnr(const QVariantMap& m)
{
    if (m_sub)   // the SPLIT receiver is a clone of this one
        m_sub->setEmnr(m);
    WdspChannel::EmnrSettings s;
    s.run = m.value(QStringLiteral("on")).toBool();
    s.gainMethod = m.value(QStringLiteral("gainMethod"), 2).toInt();
    s.npeMethod = m.value(QStringLiteral("npeMethod"), 0).toInt();
    s.aeRun = m.value(QStringLiteral("ae"), true).toBool();
    s.position = m.value(QStringLiteral("position"), 0).toInt();
    s.post2Run = m.value(QStringLiteral("post2Run"), false).toBool();
    s.post2Factor = m.value(QStringLiteral("post2Factor"), 15.0).toDouble();
    s.post2Nlevel = m.value(QStringLiteral("post2Nlevel"), 15.0).toDouble();
    s.post2Taper = m.value(QStringLiteral("post2Taper"), 12).toInt();
    s.post2Rate = m.value(QStringLiteral("post2Rate"), 5.0).toDouble();
    // Build 984: AetherRX's NR2 MASK sliders (WDSP patch 34).
    s.q = m.value(QStringLiteral("q"), 0.2).toDouble();
    s.gainMax = m.value(QStringLiteral("gainMax"), 0.0).toDouble();   // build 985
    s.maskFloor = m.value(QStringLiteral("maskFloor"), 0.0).toDouble();
    s.smoothTau = m.value(QStringLiteral("smoothTau"), 0.0).toDouble();
    if (s == m_emnr)
        return;
    if (s.run != m_emnr.run)
        qCInfo(lcHl2RxDsp) << "NR2 (WDSP EMNR)" << (s.run ? "on" : "off") << "gain method" << s.gainMethod
                           << "NPE" << s.npeMethod << "AE" << s.aeRun
                           << (s.position == 0 ? "before the AGC" : "after the AGC");
    m_emnr = s;
    if (canPushToChannel())
        applyEmnr();
}

void Hl2RxDsp::setNnrCw(const QVariantMap& m)
{
    if (m_sub)   // the SPLIT receiver is a clone of this one
        m_sub->setNnrCw(m);
    const bool on = m.value(QStringLiteral("on")).toBool();
    const int slot = std::clamp(m.value(QStringLiteral("slot"), 2).toInt(), 2, 3);
    const double floorDb = m.value(QStringLiteral("maskFloor"), -25.0).toDouble();
    if (on == m_nnrCwOn && slot == m_nnrCwSlot && floorDb == m_nnrCwFloorDb)
        return;
    if (on != m_nnrCwOn || (on && slot != m_nnrCwSlot))
        qCInfo(lcHl2RxDsp) << "NNR CW (WDSP 2.11)" << (on ? "on," : "off")
                           << (on ? (slot == 3 ? "Premium model" : "Standard model") : "")
                           << "mask floor" << floorDb << "dB";
    m_nnrCwOn = on;
    m_nnrCwSlot = slot;
    m_nnrCwFloorDb = floorDb;
    if (canPushToChannel())
        applyNnrCw();
}

void Hl2RxDsp::setFmTone(const QVariantMap& m)
{
    if (m_sub)   // the SPLIT receiver is a clone of this one
        m_sub->setFmTone(m);
    WdspChannel::FmTone t;
    t.squelch = m.value(QStringLiteral("squelch")).toBool();
    t.squelchHz = m.value(QStringLiteral("squelchHz"), 100.0).toDouble();
    t.scan = m.value(QStringLiteral("scan")).toBool();
    t.notch = m.value(QStringLiteral("notch"), true).toBool();
    t.notchHz = m.value(QStringLiteral("notchHz"), 254.1).toDouble();
    const double dev = std::clamp(m.value(QStringLiteral("deviationHz"), 5000.0).toDouble(),
                                  1000.0, 10000.0);
    if (t == m_fmTone && dev == m_fmDeviationHz)
        return;
    qCInfo(lcHl2RxDsp).nospace() << "FM: tone squelch " << (t.squelch ? "on " : "off ")
                                 << t.squelchHz << " Hz, scan " << (t.scan ? "on" : "off")
                                 << ", notch " << (t.notch ? "on " : "off ") << t.notchHz
                                 << " Hz, deviation " << dev << " Hz";
    m_fmTone = t;
    m_fmDeviationHz = dev;
    if (!t.squelch && !t.scan)
        m_fmToneValid.store(false, std::memory_order_relaxed);
    if (canPushToChannel())
        applyFmTone();
}

void Hl2RxDsp::applyFmTone()
{
    if (!m_channel->setFmTone(m_fmTone))
        qCWarning(lcHl2RxDsp) << "FM tone options refused by the channel; re-applied on the next configure()";
    // Inert outside FM (fmd's again only); the channel refuses it in WBFM.
    if (m_config.mode == WdspChannel::Mode::Fm)
        (void)m_channel->setFmDeviation(m_fmDeviationHz);
}

void Hl2RxDsp::applyNnrCw()
{
    if (!m_channel->setNnrCw(m_nnrCwOn, m_nnrCwSlot, m_nnrCwFloorDb))
        qCWarning(lcHl2RxDsp) << "NNR CW refused by the channel; re-applied on the next configure()";
}

void Hl2RxDsp::applyEmnr()
{
    if (!m_channel->setEmnr(m_emnr))
        qCWarning(lcHl2RxDsp) << "NR2 (WDSP EMNR) refused by the channel; re-applied on the next configure()";
    // Build 592: a channel made anew during an over is frozen too.
    if (m_emnrFrozen && !m_channel->setEmnrFreeze(true))
        m_emnrFrozen = false;   // tried again on the next block of the over
}

void Hl2RxDsp::setEmnrFrozen(bool frozen)
{
    // ANAN fork build 592 (operator, 21.11: "a strong burst of noise from NR2
    // on the return to receive ... during transmit the processing must be
    // frozen in every noise reduction and resume after the guard interval,
    // so the transmission does not get into it and spoil its statistics").
    if (frozen == m_emnrFrozen || !m_channel)
        return;
    if (m_channel->setEmnrFreeze(frozen))
        m_emnrFrozen = frozen;   // refused (a reconfigure): the next block retries
}

void Hl2RxDsp::applyAnf()
{
    const bool run = anfInCircuit();
    if (!m_channel->setAnf(run, anfGainForLevel(m_anfLevel))) {
        qCWarning(lcHl2RxDsp) << "ANF" << (run ? "on" : "off") << "level" << m_anfLevel
                              << "refused by the channel; held and re-applied on"
                                 " the next configure()";
    }
}

bool Hl2RxDsp::applyFilterTaps(int notchCount, int hysteresisFromTaps)
{
    // A change is one filter refill (setFilterTaps keeps notches and shift,
    // re-plans six FIR cores under the FFTW lock), only ever at a moment the
    // operator caused: a mode change, a filter edge across the threshold, the
    // first notch or the last one gone. Unchanged costs nothing.
    const int current = m_channel->config().filterTaps;
    const int basis = hysteresisFromTaps > 0 ? hysteresisFromTaps : current;
    const int wanted = tapsForBlock(effectiveFilterTaps(m_config.mode, m_config.filterLowHz,   // build 1065
                                                        m_config.filterHighHz, notchCount,
                                                        basis),
                                    m_channel->config().dspBlockSize);
    if (wanted == current)
        return true;
    if (m_refuseFilterTapsForTest || !m_channel->setFilterTaps(wanted)) {
        qCWarning(lcHl2RxDsp) << "could not change the RX filter length" << current
                              << "->" << wanted << "taps; it stays at" << current
                              << "until the next mode, filter or notch change";
        return false;
    }
    return true;
}

void Hl2RxDsp::applyMinimumPhaseForMode()
{
    // The phase follows the mode (rxMinimumPhaseFor), so a change INTO or OUT
    // OF CW has to move it too. WdspChannel::setMinimumPhase() returns early
    // when the phase is already right, so SSB <-> digital costs nothing; a
    // real switch re-designs the six masks under the FFTW lock, ~27 ms of
    // control-path work measured on a cold cache (the design FFTs plan with
    // FFTW_ESTIMATE, WDSP patch 12 -- a measured plan here took over a minute,
    // on the thread that paces EP2), and the notch database survives it.
    const bool wanted = rxMinimumPhaseFor(m_config.mode) && !m_linearWanted;   // build 441
    if (!m_channel->setMinimumPhase(wanted)) {
        qCWarning(lcHl2RxDsp) << "could not switch the RX filter to"
                              << (wanted ? "minimum" : "linear")
                              << "phase for the new mode; receive latency stays"
                                 " as it was until the next mode change or"
                                 " rebuild";
    }
}

void Hl2RxDsp::setFilter(double lowHz, double highHz)
{
    if (m_sub)   // build 470: the SPLIT receiver is a clone of this one
        m_sub->setFilter(lowHz, highHz);
    m_config.filterLowHz = lowHz;
    m_config.filterHighHz = highHz;
    {
        std::lock_guard<std::mutex> lock(m_filterMutex);
        if (!m_filterThread.joinable())
            m_filterThread = std::thread([this] { filterWorkerLoop(); });
        m_filterWantLo = lowHz;
        m_filterWantHi = highHz;
        m_filterPending = true;
    }
    m_filterCv.notify_one();
    // The filter LENGTH (CW only: rxFilterTapsFor) stays a control operation
    // here: RXASetNC re-plans the FIR cores. Unchanged length costs nothing.
    if (m_channel && canPushToChannel())
        applyFilterTaps(static_cast<int>(m_notches.size()));
}

void Hl2RxDsp::filterWorkerLoop()
{
    int refusals = 0;
    for (;;) {
        double lo = 0.0, hi = 0.0;
        {
            std::unique_lock<std::mutex> lock(m_filterMutex);
            m_filterCv.wait(lock, [this] { return m_filterQuit || m_filterPending; });
            if (m_filterQuit)
                return;
            lo = m_filterWantLo;
            hi = m_filterWantHi;
            m_filterPending = false;
        }
        bool done = true;
        {
            std::lock_guard<std::mutex> life(m_channelLifeMutex);
            if (m_channel)
                done = m_channel->setFilterLive(lo, hi);
        }
        if (done) {
            refusals = 0;
        } else if (++refusals <= 50) {
            // A control operation was in progress, or the mode refuses these
            // edges. Try again shortly unless newer edges have arrived; edges
            // still refused after 50 tries (1 s) are invalid for the mode and
            // dropped, as setFilter() would have refused them.
            std::unique_lock<std::mutex> lock(m_filterMutex);
            if (!m_filterPending && !m_filterQuit) {
                m_filterCv.wait_for(lock, std::chrono::milliseconds(20),
                                    [this] { return m_filterQuit || m_filterPending; });
                if (!m_filterPending && !m_filterQuit) {
                    m_filterWantLo = lo;
                    m_filterWantHi = hi;
                    m_filterPending = true;
                }
            }
        } else {
            refusals = 0;
            qCWarning(lcHl2RxDsp) << "RX passband" << lo << ".." << hi
                                  << "Hz refused by the WDSP channel; keeping the previous one";
        }
    }
}

void Hl2RxDsp::setAgc(int agcMode, double maximumGainDb)
{
    if (m_sub)   // build 470: a clone of this one; build 489: its own gain if it has one
        m_sub->setAgc(agcMode, std::isfinite(m_subAgcTop) ? m_subAgcTop : maximumGainDb);
    m_config.agcMode = agcMode;
    m_config.maximumAgcGainDb = maximumGainDb;
    if (canPushToChannel())
        m_channel->setAgc(agcMode, maximumGainDb);
}

void Hl2RxDsp::setBinaural(bool on)
{
    if (m_sub)   // build 470: the SPLIT receiver is a clone of this one
        m_sub->setBinaural(on);
    m_binaural = on;
    if (canPushToChannel())
        m_channel->setBinaural(on);
}

void Hl2RxDsp::setGraphicEq(bool on, const std::array<double, 8>& gainsDb)
{
    if (m_sub)   // the SPLIT receiver is a clone of this one
        m_sub->setGraphicEq(on, gainsDb);
    m_geqOn = on;
    m_geqDb = gainsDb;
    if (canPushToChannel())
        m_channel->setGraphicEq(on, gainsDb);
}

void Hl2RxDsp::setAudioMuted(bool muted)
{
    if (m_sub)   // build 470: the SPLIT receiver is a clone of this one
        m_sub->setAudioMuted(muted);
    // On the release edge xmeter's average has integrated every zero clocked in
    // while muted (the first unmuted block read -224.5 dBFS vs -10.5 before), so
    // the S-meter would dive on unkey. Unlike the blanker it can't be skipped,
    // so the settle window waits it out.
    // ANAN-100D port (operator, 31.10: "a full-duplex radio -- the whole
    // receiver, down to the audio, runs through the transmission without a
    // break"): the mute is on the OUTPUT only. The channel keeps processing
    // the real IQ, so its filters, AGC, meters and blanker never restart;
    // nothing is reset or settled at the release edge (the AGC hold for the
    // over is setAgcTxHold()). The output stays silent 200 ms longer: the
    // chain's pipeline still holds audio of the over (our own transmitter at
    // the held gain, and the AGC's pop at its end) -- measured on the WDSP
    // bench (scratchpad/rxagc/t3).
    // Build 583: the tail is counted from the unkey (applyAgcHold); the
    // host's unmute adds only a short floor, so the output never opens on
    // the very block the mute lifted.
    if (m_audioMuted && !muted)
        m_outMuteFrames = std::max(m_outMuteFrames,
            static_cast<int>(m_config.audioSampleRateHz * kOverMinAfterUnmuteMs / 1000.0));
    if (muted) {   // the host has keyed: its mute and hold take over
        m_pressBlankFrames = 0;
        m_pressHold = false;
    }
    m_audioMuted = muted;
    // The noise blanker triggers on magnitude vs a running average, so the
    // muted zeros would make the first real sample look like an impulse.
    // Holding makes processIq skip the stage, keeping the pre-TX average.
    // Nothing is flushed on release: a flush leaves it unarmed ~200 ms at
    // backtau 0.05 s (#5499 item 3). The hold sits inside the m_nbActive gate,
    // so with the blanker off (the default) it does nothing.
}

void Hl2RxDsp::setAgcTxHold(bool on)
{
    if (m_sub)   // build 470: the SPLIT receiver is a clone of this one
        m_sub->setAgcTxHold(on);
    m_hostHold = on;
    applyAgcHold();
}

void Hl2RxDsp::endPressBlank()
{
    // ANAN fork build 881: the receiver plays through the transmission, so
    // the blank the radio's PTT edge started (pressBlank) ends here instead
    // of after its 500 ms.
    if (m_pressBlankFrames == 0 && !m_pressHold)
        return;
    m_pressBlankFrames = 0;
    m_pressHold = false;
    applyAgcHold();
}

void Hl2RxDsp::pressBlank()
{
    // ANAN-100D port (log 31.10 19:15: PC audio peaked 0.86 at every CW
    // over): the radio's own keyer puts RF out at the paddle; the host keys
    // ~65 ms after the radio's PTT status, and that status is ~30 ms behind
    // the receiver's IQ. Called on this thread at the status edge: the output
    // goes silent and the AGC holds at once; the host's mute/hold take over
    // when it keys (500 ms at most if it never does).
    if (m_audioMuted)
        return;
    m_pressHold = true;
    m_pressBlankFrames = m_config.audioSampleRateHz / 2;
    applyAgcHold();
}

double Hl2RxDsp::overFilterTailMs() const
{
    // What the filters hold of the over: (taps - 1) / 2 at 48 kHz for each
    // bandpass running, and NR2's overlap-add delay. Used only if the flush
    // is refused (the old guard, builds 583..600).
    const int taps = m_channel ? m_channel->config().filterTaps : kRxShortFilterTaps;
    const auto mode = m_config.mode;
    // Build 587: WDSP's NR2 (EMNR) runs bp1 too (RXAbp1Check) and adds its
    // overlap-add delay, fsize - fsize / ovrlp = 4096 - 1024 at 48 kHz.
    const bool emnr = m_emnr.run;
    // Build 1204: the CW NNR runs bp1 as well and adds its own delay, 51.17 ms
    // (Standard) / 43.17 ms (Premium), plus the training-band filter's.
    const bool nnrCw = m_nnrCwOn;
    const bool bp1 = anfInCircuit() || emnr || nnrCw || mode == WdspChannel::Mode::Am
                     || mode == WdspChannel::Mode::Sam || mode == WdspChannel::Mode::Fm;
    return (bp1 ? 2.0 : 1.0) * (taps - 1) / 2.0 * 1000.0 / kWdspDspSampleRateHz
           + (emnr ? (4096.0 - 1024.0) * 1000.0 / kWdspDspSampleRateHz : 0.0)
           + (nnrCw ? 55.0 : 0.0) + 30.0;
}

double Hl2RxDsp::overBlankMs() const
{
    // Whole input blocks: kOverInputTailMs, and never fewer than the
    // exchange queue's blocks.
    const double blockMs = m_config.inputSampleRateHz > 0
        ? 1000.0 * m_config.dspBlockSize / m_config.inputSampleRateHz : 0.0;
    if (blockMs <= 0.0)
        return kOverInputTailMs;
    const int blocks = std::max(kOverFlushQueueBlocks,
                                static_cast<int>(std::ceil(kOverInputTailMs / blockMs - 1e-9)));
    return blocks * blockMs;
}

double Hl2RxDsp::overTailMs() const
{
    // Build 601: the blanked IQ, the blocks still in the exchange (the queue
    // and the one in flight) and the AGC's look-ahead (n_tau 4 x attack 1 ms,
    // RXA.c; its ring is emptied too, the output resampler's few samples are
    // in the margin). NR2 adds its own delay when it is unfrozen (below).
    const double blockMs = m_config.inputSampleRateHz > 0
        ? 1000.0 * m_config.dspBlockSize / m_config.inputSampleRateHz : 0.0;
    const double agcMs = 4.0;
    return overBlankMs() + (kOverFlushQueueBlocks + 1) * blockMs + agcMs + kOverMarginMs;
}

void Hl2RxDsp::applyAgcHold()
{
    // ANAN-100D port: the AGC follows our own transmitter during the over
    // (so nothing in the chain is driven out of range) and is put back at
    // its level from before the over when it ends (WDSP patch 24) -- the
    // lowest of the ~400 ms before the edge (our own transmitter only raises
    // it; the radio keys itself ~100 ms before the host knows). So the audio
    // is back at once after the over, not after a ~2 s AGC recovery, and
    // every stage keeps processing throughout.
    const bool on = m_hostHold || m_pressHold;
    if (on == m_agcTxHeld || !m_channel)
        return;
    if (on) {
        m_preOverIqPk = m_iqPkEma;   // build 616
        m_overWatch = false;
        double v = 0.0;
        const std::size_t n = m_agcVoltsRing.size();
        for (std::size_t k = 1; k <= 75 && k <= n; ++k) {
            const double x = m_agcVoltsRing[(m_agcVoltsPos + n - k) % n];
            if (x > 0.0 && (v == 0.0 || x < v))
                v = x;
        }
        m_preOverAgcVolts = v;
        // The S-meter's reading before the over, the same way. The meter
        // sits behind the CW filter's ~85 ms delay, so at the status edge
        // these readings are all from before our own carrier.
        double sm = 0.0;
        bool any = false;
        for (std::size_t k = 1; k <= 20 && k <= m_smRing.size(); ++k) {
            const double x = m_smRing[(m_smPos + m_smRing.size() - k) % m_smRing.size()];
            if (x > -300.0 && x < 0.0 && (!any || x < sm)) {   // 0 = not yet written
                sm = x;
                any = true;
            }
        }
        m_preOverSMeterDb = any ? sm : -400.0;
        m_restorePending = false;
        if (m_spectrum)
            m_spectrum->markOverStart();
        setEmnrFrozen(true);   // build 592
        // Build 601: a re-key inside the blanked tail ends it.
        if (m_overBlankInFrames > 0 || m_overFlushPending)
            m_channel->setNoiseBlankerHold(false);
        m_overBlankInFrames = 0;
        m_overFlushPending = false;
    } else {
        // Put back when the over has left the chain, not now: the filters
        // ahead of the AGC and the meter still hold it. Build 583: as long
        // as the chain in use needs (overTailMs), from here -- the unkey.
        // Build 601: the IQ tail of the over goes in as zeros, then the
        // filters are emptied (processIqBlock), as Thetis' flush at the unkey.
        const double tailMs = overTailMs();
        const double blankMs = overBlankMs();
        m_overBlankInFrames = static_cast<int>(std::lround(m_config.inputSampleRateHz * blankMs / 1000.0));
        m_overFlushPending = true;
        m_overFlushRetries = 0;
        m_overBlankedFrames = 0;      // build 616: the guard follows the markers
        m_overWatch = true;
        m_overOutPkMax = 0.0f;
        m_overDropSeen = false;
        m_channel->setNoiseBlankerHold(true);   // the blanker does not learn the zeros
        if (tailMs != m_lastOverTailMs) {
            m_lastOverTailMs = tailMs;
            qCInfo(lcHl2RxDsp).nospace() << "RX over tail " << tailMs << " ms from the unkey: IQ "
                << blankMs << " ms blanked, then the filters flushed ("
                << (m_channel ? m_channel->config().filterTaps : 0) << " taps"
                << (anfInCircuit() ? ", ANF" : "") << (m_emnr.run ? ", NR2 + its delay" : "") << ")";
        }
        m_outMuteFrames = std::max(m_outMuteFrames,
            static_cast<int>(std::ceil(m_config.audioSampleRateHz * tailMs / 1000.0)));
        m_restorePending = true;
        // The panadapter's FFT sees the IQ undelayed: its average goes back
        // 60 ms of IQ after the release (MOX off reaching the radio and its
        // DUC FIFO draining), not with the AGC.
        m_specRestoreSamples = m_config.inputSampleRateHz * 6 / 100;
    }
    m_agcTxHeld = on;
}

void Hl2RxDsp::setSpectrumRateFps(int fps)
{
    m_spectrumIntervalMs = fps > 0 ? (1000 / fps) : 0;
    // Do NOT reset the clock or the last-emit stamp. A rate change mid-stream
    // should take effect on the next frame that comes due, not grant an
    // immediate extra one — an operator dragging the FPS slider would
    // otherwise fire a frame per drag step, which is exactly the burst this
    // cap exists to prevent.
}

void Hl2RxDsp::setSpectrumAverageMs(int ms)
{
    m_spectrumAverageMs = ms > 0 ? ms : 0;
    // Not gated on canPushToChannel(): the spectrum is ours, not WDSP's, and
    // touching it takes no WDSP lock. A rebuild in flight will re-apply this
    // from the member at the swap anyway.
    if (m_spectrum)
        m_spectrum->setAverageTimeMs(static_cast<double>(m_spectrumAverageMs));
}

void Hl2RxDsp::setSpectrumLogAverage(bool on)
{
    m_spectrumLogAverage = on;
    if (m_spectrum)
        m_spectrum->setLogAverage(on);
}

void Hl2RxDsp::setSpectrumFftSize(int fftSize)
{
    if (fftSize < 256 || fftSize == m_config.fftSize || m_config.inputSampleRateHz <= 0)
        return;
    // Hl2Spectrum's constructor takes the FFTW setup lock itself.
    auto next = std::make_unique<Hl2Spectrum>(
        fftSize, static_cast<double>(m_config.inputSampleRateHz));
    next->setAverageTimeMs(static_cast<double>(m_spectrumAverageMs));
    next->setLogAverage(m_spectrumLogAverage);
    // ANAN-100D port (operator: "on zoom the FFT buffer is cleared now and
    // then -- just overwrite with new data"): the new size starts from the old
    // average, not from nothing.
    if (m_spectrum)
        next->seedFrom(*m_spectrum);
    m_spectrum = std::move(next);
    m_spectrum->setSlidingWindow(true);   // build 225: fine bins at the full frame rate
    m_config.fftSize = fftSize;
    m_specHeld = false;   // build 551: a held frame is of the old size
}

void Hl2RxDsp::shiftSpectrum(double deltaHz)
{
    if (!m_spectrum || m_config.inputSampleRateHz <= 0 || m_config.fftSize <= 0)
        return;
    const double binHz = static_cast<double>(m_config.inputSampleRateHz) / m_config.fftSize;
    m_spectrum->shiftBins(static_cast<int>(std::lround(deltaHz / binHz)));
}

// ANAN fork build 551 (operator, 20.11: "the panadapter still jerks while I
// drag it, and at 48 kHz the jerks are very frequent"). After an NCO move the
// window is emptied (it holds IQ of the old NCO), and the next frame needs a
// whole new one: fftSize / rate -- 8192 points are 43 ms at 192 kHz and
// 171 ms at 48 kHz (341 ms zoomed in), plus the 12 ms skipped. For that long
// no frame was published, while the backend went on moving the view with the
// drag: the panadapter showed the last frame, cut for where the view WAS, and
// jumped when frames came back. A drag across the screen moves the NCO five
// or six times at any rate; only the length of each gap grows as the rate
// falls. Now the last frame is kept, moved onto the new axis as the average
// is, and published again at the frame rate until a real one is ready -- the
// backend cuts each for where the view is now, so the picture follows the
// drag; its content is as old as the gap. Newly uncovered bins hold the
// level at the edge of the usable span (there is no data for them yet; they
// are marked unsettled by Hl2Spectrum as before).
static void shiftHeldBins(std::vector<float>& v, int k)
{
    const int n = static_cast<int>(v.size());
    if (k == 0 || n < 64)
        return;
    const int inset = n / 10;   // the usable span ends 10 % in
    if (k > 0) {
        for (int i = 0; i < n - k; ++i)
            v[static_cast<std::size_t>(i)] = v[static_cast<std::size_t>(i + k)];
        const float fill = v[static_cast<std::size_t>(std::max(0, n - k - 1 - inset))];
        for (int i = n - k; i < n; ++i)
            v[static_cast<std::size_t>(i)] = fill;
    } else {
        const int m = -k;
        for (int i = n - 1; i >= m; --i)
            v[static_cast<std::size_t>(i)] = v[static_cast<std::size_t>(i - m)];
        const float fill = v[static_cast<std::size_t>(std::min(n - 1, m + inset))];
        for (int i = 0; i < m; ++i)
            v[static_cast<std::size_t>(i)] = fill;
    }
}

void Hl2RxDsp::publishHeldSpectrum()
{
    if (!m_specHeld)
        return;
    if (!m_heldClock.isValid())
        m_heldClock.start();
    const qint64 now = m_heldClock.elapsed();
    const qint64 every = m_spectrumIntervalMs > 0 ? m_spectrumIntervalMs : 33;
    if (m_heldLastMs >= 0 && now - m_heldLastMs < every)
        return;
    m_heldLastMs = now;
    emit spectrumReady(m_heldBins, m_heldRaw);
}

void Hl2RxDsp::ncoMoved(double deltaHz, bool holdFrame)
{
    // Build 551: keep the last published frame (m_bins and the spectrum's
    // raw bins hold it until the next transform) and move it with the axis.
    if (!holdFrame)
        m_specHeld = false;   // build 557: the backend starts the picture afresh
    if (holdFrame && m_spectrum && m_config.inputSampleRateHz > 0 && m_config.fftSize >= 64) {
        const std::size_t n = static_cast<std::size_t>(m_config.fftSize);
        const double binHz = static_cast<double>(m_config.inputSampleRateHz) / m_config.fftSize;
        const int k = static_cast<int>(std::lround(deltaHz / binHz));
        if (!m_specHeld && m_bins.size() == n && m_spectrum->rawBins().size() == n) {
            m_heldBins = m_bins;
            m_heldRaw = m_spectrum->rawBins();
            m_specHeld = true;
        }
        // Build 557: held for any move that leaves some of the old span
        // (the backend says when the picture starts afresh: holdFrame).
        const int all = static_cast<int>(n);
        if (m_specHeld && (m_heldBins.size() != n || k >= all || k <= -all))
            m_specHeld = false;
        if (m_specHeld) {
            shiftHeldBins(m_heldBins, k);
            shiftHeldBins(m_heldRaw, k);
            m_heldLastMs = -1;   // the first one at once
        }
    }
    shiftSpectrum(deltaHz);
    if (m_spectrum)
        m_spectrum->reset();   // the partial window is old-NCO IQ
    if (m_specHeld && m_spectrum) {
        // The bins uncovered now are unsettled from this moment, not from
        // the next real frame.
        int ulo = 0, uhi = 0;
        if (!m_spectrum->unsettledBins(ulo, uhi))
            ulo = uhi = 0;
        m_unsettled.store((static_cast<std::uint64_t>(static_cast<std::uint32_t>(ulo)) << 32)
                              | static_cast<std::uint32_t>(uhi),
                          std::memory_order_relaxed);
    }
    m_specSkipSamples = m_config.inputSampleRateHz * kNcoMoveSettleMs / 1000;
    // ANAN fork build 629 (operator, 22.11: "the fade happens only without
    // zoom, when the whole panadapter moves -- the receiver retunes; remove
    // those 20 ms, I think they are not needed, and we will see"). The audio
    // dip (3 ms down, silence, 5 ms up, from the next output block) is gone:
    // it landed at once on the output while the retuned IQ reaches it only
    // a pipeline later, so it cut the audio after the new sound had started.
    m_dipTotalFrames = 0;
    m_dipFrames = 0;
}

void Hl2RxDsp::dropSpectrumAverage()
{
    if (!m_spectrum)
        return;
    // The window accumulate() holds between due frames is old-axis IQ too;
    // keeping it would seed the fresh average with the old spectrum.
    m_spectrum->reset();
    m_spectrum->dropAverage();
    m_specHeld = false;   // build 551: the old spectrum is not shown again
}

void Hl2RxDsp::setSubReceiver(bool on, double shiftHz)
{
    ++m_subGeneration;   // a build still running for an earlier request is dropped
    m_subPcm.clear();
    if (!on) {
        if (m_sub)
            qCInfo(lcHl2RxDsp) << "split receiver off";
        m_sub.reset();
        m_subAgcTop = std::numeric_limits<double>::quiet_NaN();   // build 489
        return;
    }
    m_subShiftHz = shiftHz;
    if (m_sub) {
        m_sub->setShift(shiftHz);
        return;
    }
    startSubBuild();
}

void Hl2RxDsp::setSubAgcGain(double maximumGainDb)
{
    m_subAgcTop = maximumGainDb;
    if (m_sub)
        m_sub->setAgc(m_config.agcMode,
                      std::isfinite(m_subAgcTop) ? m_subAgcTop : m_config.maximumAgcGainDb);
}

void Hl2RxDsp::setSubShift(double shiftHz)
{
    m_subShiftHz = shiftHz;
    if (m_sub)
        m_sub->setShift(shiftHz);
}

void Hl2RxDsp::startSubBuild()
{
    // A fresh Hl2RxDsp on this thread, given this receiver's state now (its
    // setters only record while its build runs; installChannel() applies
    // them), built on a worker thread, installed back here.
    ++m_subGeneration;
    m_sub.reset();
    m_subPcm.clear();
    auto sub = std::make_unique<Hl2RxDsp>(nullptr);
    sub->m_isSubDsp = true;   // build 613: not marked in the unkey timeline
    connect(sub.get(), &Hl2RxDsp::audioReady, this, [this](const std::vector<float>& pcm) {
        // Same thread, called from inside m_sub->processIqBlock() below.
        m_subPcm.insert(m_subPcm.end(), pcm.begin(), pcm.end());
        const std::size_t cap = std::max<std::size_t>(4 * pcm.size(), 8192);
        if (m_subPcm.size() > cap)
            m_subPcm.erase(m_subPcm.begin(),
                           m_subPcm.begin() + static_cast<std::ptrdiff_t>(m_subPcm.size() - cap));
    }, Qt::DirectConnection);
    // Build 472 (operator, 17.11: "the sub receiver needs its level"): its
    // meter, on the detector this receiver uses (Setup > Receive).
    connect(sub.get(), &Hl2RxDsp::meterUpdate, this, [this](float dbfs) {
        if (m_sub && m_sub->sMeterPeak() != sMeterPeak())
            m_sub->setSMeterPeak(sMeterPeak());
        emit subMeterUpdate(dbfs);
    }, Qt::DirectConnection);
    sub->setSMeterPeak(sMeterPeak());
    sub->setNoiseBlanker(m_nbKind, m_nbLevel, m_nbFill);
    sub->setSquelch(m_squelchOn, m_squelchLevel, m_squelchOffsetDb);
    sub->setAgcOffLevel(m_agcOffLevel);
    sub->setApf(m_apfOn, m_apfLevel, m_apfCenterHz);
    sub->setAnf(m_anfOn, m_anfLevel);
    {   // build 587
        sub->m_emnr = m_emnr;
        if (sub->canPushToChannel())
            sub->applyEmnr();
    }
    {   // build 1204
        sub->m_nnrCwOn = m_nnrCwOn;
        sub->m_nnrCwSlot = m_nnrCwSlot;
        sub->m_nnrCwFloorDb = m_nnrCwFloorDb;
        if (sub->canPushToChannel())
            sub->applyNnrCw();
    }
    {   // build 1230
        sub->m_fmTone = m_fmTone;
        sub->m_fmDeviationHz = m_fmDeviationHz;
        if (sub->canPushToChannel())
            sub->applyFmTone();
    }
    sub->setLinearPhaseWanted(m_linearWanted);
    sub->setBinaural(m_binaural);
    sub->setGraphicEq(m_geqOn, m_geqDb);   // build 717
    sub->setAudioMuted(m_audioMuted);
    sub->setAgcTxHold(m_hostHold);
    sub->setShift(m_subShiftHz);
    Config cfg = m_config;
    cfg.blockForOutput = false;
    if (std::isfinite(m_subAgcTop))   // build 489: its own AGC gain survives a rebuild
        cfg.maximumAgcGainDb = m_subAgcTop;
    sub->beginRebuild(cfg);
    const auto nbKind = m_nbKind;
    const int nbLevel = m_nbLevel;
    const auto nbFill = m_nbFill;
    const std::uint64_t gen = m_subGeneration;
    m_sub = std::move(sub);
    QPointer<Hl2RxDsp> self(this);
    std::thread([self, gen, cfg, nbKind, nbLevel, nbFill] {
        auto built = std::make_shared<RebuildResult>(buildChannel(cfg, nbKind, nbLevel, nbFill));
        if (!self)
            return;
        QMetaObject::invokeMethod(self.data(), [self, gen, built] {
            if (!self || gen != self->m_subGeneration || !self->m_sub)
                return;   // switched off or asked again meanwhile
            if (!built->channel) {
                qCWarning(lcHl2RxDsp) << "split receiver: WDSP channel not built:"
                                      << QString::fromStdString(built->error);
                self->m_sub.reset();
                return;
            }
            self->m_sub->installRebuiltChannel(std::move(*built));
            qCInfo(lcHl2RxDsp) << "split receiver on, WDSP channel"
                               << self->m_sub->wdspChannelId();
        }, Qt::QueuedConnection);
    }).detach();
}

void Hl2RxDsp::setShift(double shiftHz)
{
    m_shiftHz = shiftHz;
    // ANAN fork build 527 (operator, 19.11: "the filter does not follow the
    // mouse, it comes with a huge delay"; log of build 526: every stall of
    // this thread while an edge was dragged was "setSubShift", 65..195 ms).
    // OUR ERROR: the backend sends the sub receiver's shift again with every
    // slice state it publishes -- with every step of a dragged edge -- and
    // WdspChannel::setShift() is a control call that waits for a live filter
    // design (the notch database moves with the shift), 65 ms each on this
    // radio. Each mouse step so stopped this thread for one or two designs,
    // and the steps queued up behind each other: that was the delay, and the
    // audio stopping. A shift this channel already has is not sent again.
    if (!canPushToChannel())
        return;
    if (m_channel.get() == m_shiftPushedChannel && shiftHz == m_shiftPushedHz)
        return;
    if (m_channel->setShift(shiftHz)) {
        m_shiftPushedChannel = m_channel.get();
        m_shiftPushedHz = shiftHz;
    } else {
        m_shiftPushedChannel = nullptr;   // refused: the next call tries again
    }
}

void Hl2RxDsp::addNotch(int index, double centerHz, double widthHz, bool active)
{
    // Clamp to what this channel can actually produce. WDSP would accept a
    // narrower request and quietly widen it, leaving the operator with a notch
    // wider than the one drawn on the panadapter and no way to tell.
    widthHz = std::max(widthHz, kMinNotchWidthHz);
    if (index < 0 || index > static_cast<int>(m_notches.size()))
        return;
    // Build 1238: the tune frequency may be waiting (coalesced, or held while
    // there was no notch): the centres are absolute, so it goes first.
    if (m_notchTuneDirty && canPushToChannel() && m_channel->setNotchTuneFrequency(m_notchTuneHz))
        m_notchTuneDirty = false;
    // WDSP first; the mirror takes the entry only if WDSP accepted it, since a
    // refused entry would put every higher index out of step. With no channel
    // or a rebuild in flight only the mirror takes it and the swap replays it
    // (pushing then would block on the build's setup mutex).
    // The length goes up first, and is checked: on the 4096-tap filter WDSP
    // would widen a 50 Hz notch to 100 Hz, wider than the one drawn. A raise
    // that did not land refuses the notch like a WDSP refusal; the next notch,
    // mode or filter change retries it.
    if (canPushToChannel() && !applyFilterTaps(static_cast<int>(m_notches.size()) + 1)) {
        qCWarning(lcHl2RxDsp) << "notch at" << centerHz << "Hz not applied: the RX filter"
                              << "could not be lengthened to the" << kRxFilterTaps
                              << "taps its" << widthHz << "Hz width needs";
        return;
    }
    if (canPushToChannel() && !m_channel->addNotch(index, centerHz, widthHz, active))
        return;
    m_notches.insert(m_notches.begin() + index, Notch {centerHz, widthHz, active, false});
    qCInfo(lcHl2RxDsp).nospace() << "notch " << index << " added at " << centerHz << " Hz, "
                                 << widthHz << " Hz wide (" << m_notches.size() << " in all)";
}

void Hl2RxDsp::clearNotches()
{
    // Delete from the top down so each removal is the last index — WDSP closes
    // the gap on every delete, exactly as removeNotch() relies on.
    //
    // And drop each mirror entry only once WDSP has let go of it, for the reason
    // addNotch() gives: a mirror that empties while the database does not would
    // put every index one notch out — and the caller this exists for is seeding,
    // which would then stack a second copy on top of the set it meant to replace.
    for (int index = static_cast<int>(m_notches.size()) - 1; index >= 0; --index) {
        if (canPushToChannel() && !m_channel->removeNotch(index))
            return;
        m_notches.pop_back();
    }
}

void Hl2RxDsp::editNotch(int index, double centerHz, double widthHz, bool active)
{
    widthHz = std::max(widthHz, kMinNotchWidthHz);
    if (index < 0 || index >= static_cast<int>(m_notches.size()))
        return;
    // Build 1238: a dragged notch sends an edit per mouse step, each a filter
    // design. The mirror takes it now, marked; applyPendingNotches() gives the
    // channel the latest one (and retries one it refused). A rebuild replays
    // the mirror, so a pending edit is not lost there either.
    m_notches[static_cast<std::size_t>(index)] = Notch {centerHz, widthHz, active, true};
    scheduleNotchApply();
}

void Hl2RxDsp::scheduleNotchApply()
{
    if (!m_notchTimer) {
        // Made here, on this object's own thread (the DSP thread).
        m_notchTimer = new QTimer(this);
        m_notchTimer->setSingleShot(true);
        m_notchTimer->setInterval(kNotchApplyMs);
        connect(m_notchTimer, &QTimer::timeout, this, &Hl2RxDsp::applyPendingNotches);
    }
    if (!m_notchTimer->isActive())
        m_notchTimer->start();
}

void Hl2RxDsp::applyPendingNotches()
{
    if (!canPushToChannel())
        return;   // the rebuild's install replays the mirror and the tune frequency
    bool again = false;
    if (m_notchTuneDirty && !m_notches.empty()) {
        if (m_channel->setNotchTuneFrequency(m_notchTuneHz))
            m_notchTuneDirty = false;
        else
            again = true;
    }
    for (std::size_t i = 0; i < m_notches.size(); ++i) {
        Notch& n = m_notches[i];
        if (!n.dirty)
            continue;
        if (m_channel->editNotch(static_cast<int>(i), n.centerHz, n.widthHz, n.active))
            n.dirty = false;
        else
            again = true;   // refused (a control operation in flight): next time
    }
    if (again)
        scheduleNotchApply();
}

void Hl2RxDsp::removeNotch(int index)
{
    if (index < 0 || index >= static_cast<int>(m_notches.size()))
        return;
    if (canPushToChannel() && !m_channel->removeNotch(index))
        return;   // see addNotch(): the mirror must not lose what WDSP kept
    m_notches.erase(m_notches.begin() + index);
    qCInfo(lcHl2RxDsp).nospace() << "notch " << index << " removed (" << m_notches.size() << " left)";
    // The last notch gone gives the length back, after the removal.
    if (canPushToChannel())
        applyFilterTaps(static_cast<int>(m_notches.size()));
}

void Hl2RxDsp::setNotchesEnabled(bool on)
{
    m_notchesEnabled = on;
    if (canPushToChannel()) {
        m_channel->setNotchesEnabled(on);
        // clearNotches() keeps the length: it is the first half of
        // Hl2Backend::seedNotches(), which replays the set and always ends
        // here, so this is where an emptied set returns it. A disabled set
        // still holds the long filter, so re-enabling never has to raise it.
        applyFilterTaps(static_cast<int>(m_notches.size()));
    }
}

int Hl2RxDsp::notchCount() const
{
    return static_cast<int>(m_notches.size());
}

int Hl2RxDsp::rxFilterTapsInForce() const
{
    return m_channel ? m_channel->config().filterTaps : 0;
}

double Hl2RxDsp::minimumNotchWidthInForceHz() const
{
    return m_channel ? m_channel->minimumNotchWidthHz() : 0.0;
}

int Hl2RxDsp::wdspNotchCount() const
{
    return m_channel ? m_channel->notchCount() : 0;
}

void Hl2RxDsp::setNotchTuneFrequency(double tuneHz)
{
    // Build 1238: coalesced (see kNotchApplyMs). Without a notch nothing in
    // WDSP depends on it -- it is held, and addNotch() sends it first.
    if (tuneHz == m_notchTuneHz && !m_notchTuneDirty)
        return;
    m_notchTuneHz = tuneHz;
    m_notchTuneDirty = true;
    if (!m_notches.empty())
        scheduleNotchApply();
}

bool Hl2RxDsp::spectrumFrameDue()
{
    if (m_spectrumIntervalMs <= 0)
        return true;                       // uncapped
    if (!m_spectrumClock.isValid()) {
        m_spectrumClock.start();
        m_lastSpectrumMs = 0;
        return true;                       // paint the first frame immediately
    }
    return (m_spectrumClock.elapsed() - m_lastSpectrumMs) >= m_spectrumIntervalMs;
}

void Hl2RxDsp::onSequenceGap()
{
    if (!m_spectrum) {
        return;   // between rebuilds; the new spectrum starts empty
    }
    // ANAN fork build 762 (operator, 26.11: a user's panadapter and waterfall
    // stayed empty on some starts -- the starts with ~8 % of the radio's
    // packets lost, ~80 gaps a second; on the starts with none lost they
    // worked). Every gap threw the partial window away, and a window (up to
    // 8192 samples, 170 ms at 48 kHz) never filled between two gaps: no frame
    // at all. Now the first two gaps after a frame still discard the window
    // (a rare gap costs nothing, as before); from the third on, while no
    // frame has come through, the gap is let through -- the window carries
    // on across it (a lost packet is 38 samples of 8192: a slightly smeared
    // frame instead of none).
    if (m_gapResetsSinceFrame >= 2) {
        m_spectrumGapsTolerated.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ++m_gapResetsSinceFrame;
    // Counted only when something was actually in flight. A gap that lands on a
    // frame boundary discards nothing and has corrupted nothing, and counting
    // it here would make this row a second, worse copy of `droppedPackets`
    // instead of the narrower statement it exists to make.
    if (m_spectrum->reset() > 0) {
        m_spectrumGapDiscards.fetch_add(1, std::memory_order_relaxed);
    }
    // The frame-rate clock is NOT touched. spectrumFrameDue() measures the
    // operator's requested display interval, and a gap is not a frame having
    // been shown -- resetting m_lastSpectrumMs here would hand the shaper a
    // fresh interval it did not earn and drop the achieved rate by one frame
    // per gap on top of the frame already lost.
}

void Hl2RxDsp::processIqBlock(const std::vector<std::complex<float>>& iq, bool display)
{
    if (!m_channel)
        return;
    // Build 470: the SPLIT receiver hears the same I/Q (its audio is queued
    // by its audioReady and sent on with ours below, as its own stream).
    if (m_sub)
        m_sub->processIqBlock(iq, false);
    // Build 466: display = false -- the audio path only (see the header).
    if (display && m_specRestoreSamples > 0) {
        m_specRestoreSamples -= static_cast<int>(iq.size());
        if (m_specRestoreSamples <= 0 && m_spectrum && !m_agcTxHeld)
            m_spectrum->restorePreOver();
    }

    // A squelch change the channel refused, retried here: this thread is the
    // one that calls processIq(), and this block's call has not started, so
    // no callback of ours is in flight. See setSquelch().
    if (m_squelchPending && canPushToChannel())
        pushSquelchToChannel();

    // The two consumers need opposite handedness (measured; hl2_rxdsp_test,
    // hl2_shift_test): the HPSDR wire puts signals above the NCO at negative
    // frequency, and WDSP's RXA here passes the opposite sign to its passband
    // bounds. So the demodulator takes the raw wire and the spectrum the
    // conjugate. Conjugated before the frame-due branch because the accumulator
    // is fed on both paths.
    m_conjugated.resize(display ? iq.size() : 0);
    for (std::size_t n = 0; n < m_conjugated.size(); ++n)
        m_conjugated[n] = std::conj(iq[n]);

    // Build 391: the FTX mode's decoders take this receiver's I/Q themselves
    // (MicronSDR: FtUnit::iq) -- the slice's dial brought to 0 Hz, 48 kHz.
    // m_conjugated has signals above the NCO at positive frequency and the
    // slice at +m_shiftHz (shift = slice - NCO, Hl2Backend). Before any
    // filter, AGC or noise reduction of the receiver.
    {
        auto& bridge = ftx::FtxBridge::instance();
        if (display && bridge.iqOwner.load(std::memory_order_relaxed) == this
            && m_ftxTap.process(m_conjugated, m_shiftHz, m_config.inputSampleRateHz)
            && !m_ftxTap.i().empty()) {
            bridge.feedIq(m_ftxTap.q().data(), m_ftxTap.i().data(),
                          static_cast<unsigned long>(m_ftxTap.i().size()));
        }
    }

    // The FFT runs only when a frame is due (see setSpectrumRateFps); otherwise
    // the accumulator is still fed, so the next due frame is a contiguous
    // snapshot without a ~9-EP6-block refill. That keeps the achieved rate
    // independent of span; signals entirely between displayed frames are not
    // seen.
    // Build 209: IQ still on the old NCO after a retune is not spectrum.
    if (!display) {
        // Build 466: no frame -- the panadapter stands still.
    } else if (m_specSkipSamples > 0) {
        m_specSkipSamples -= static_cast<int>(m_conjugated.size());
        publishHeldSpectrum();   // build 551
    } else if (spectrumFrameDue()) {
        // "Due" STAYS true until a frame actually completes: one EP6 block is
        // 126 samples and a frame is 1024, so a frame boundary can be up to one
        // block away even with a full window behind it.
        if (m_spectrum->process(m_conjugated, m_bins) > 0) {
            int ulo = 0, uhi = 0;   // build 335
            if (!m_spectrum->unsettledBins(ulo, uhi))
                ulo = uhi = 0;
            m_unsettled.store((static_cast<std::uint64_t>(static_cast<std::uint32_t>(ulo)) << 32)
                                  | static_cast<std::uint32_t>(uhi),
                              std::memory_order_relaxed);
            emit spectrumReady(m_bins, m_spectrum->rawBins());
            m_lastSpectrumMs = m_spectrumClock.elapsed();
            m_specHeld = false;   // build 551: a real frame again
            m_gapResetsSinceFrame = 0;   // build 762
            m_spectrumFramesOut.fetch_add(1, std::memory_order_relaxed);
        } else {
            publishHeldSpectrum();   // build 551: the window is still refilling
        }
    } else {
        // Keep the window fed without paying for a transform. This is the whole
        // saving at a wide span: the FFT is skipped, not merely its emit.
        m_spectrum->accumulate(m_conjugated);
    }

    // Audio: the raw wire; see the handedness note above.
    m_iqBuffer.insert(m_iqBuffer.end(), iq.begin(), iq.end());
    const std::size_t block = static_cast<std::size_t>(m_config.dspBlockSize);
    std::size_t consumed = 0;
    while (m_iqBuffer.size() - consumed >= block) {
        // ANAN-100D port: always the real IQ, muted or not (full duplex;
        // the mute silences the output below).
        for (std::size_t n = 0; n < block; ++n) {
            // Not conjugated (see above). Hl2Backend::setSliceFrequency's shift
            // sign depends on this convention; change them together.
            m_i[n] = m_iqBuffer[consumed + n].real();
            m_q[n] = m_iqBuffer[consumed + n].imag();
        }
        consumed += block;
        // Build 616: the block's IQ peak (the guard's band level test).
        const float iqPk = std::max(anan::AnanLatencyMarks::peakOf(m_i.data(), block),
                                    anan::AnanLatencyMarks::peakOf(m_q.data(), block));
        // Build 616: the band level, learnt only on clean receive.
        if (!m_agcTxHeld && !m_audioMuted && m_outMuteFrames == 0 && m_overBlankInFrames == 0
            && !m_overFlushPending && m_pressBlankFrames == 0)
            m_iqPkEma = m_iqPkEma > 0.0f ? 0.95f * m_iqPkEma + 0.05f * iqPk : iqPk;
        // Build 616: the blank ends as soon as the IQ is back at the band level
        // (after the exchange queue's blocks), not after a fixed time.
        if (m_overBlankInFrames > 0 && m_overWatch && m_preOverIqPk > 0.0f
            && m_overBlankedFrames >= kOverFlushQueueBlocks * static_cast<int>(block)
            && iqPk <= m_preOverIqPk * kOverIqCleanRatio) {
            m_overBlankInFrames = 0;
        }

        // Build 601: the over's IQ tail as zeros, then the filters emptied
        // before the first real block (see kOverInputTailMs).
        if (m_overBlankInFrames <= 0 && m_overFlushPending) {
            if (m_channel->flushRxFilters()) {
                m_overFlushPending = false;
                m_channel->setNoiseBlankerHold(false);
            } else if (++m_overFlushRetries >= kOverFlushMaxRetries) {
                // Refused for ~a filter length: the zeros have pushed the over
                // out by now; the old guard covers what is left.
                qCWarning(lcHl2RxDsp) << "RX filter flush after the over refused"
                                      << m_overFlushRetries << "times; guard as before";
                m_overFlushPending = false;
                m_channel->setNoiseBlankerHold(false);
                m_outMuteFrames = std::max(m_outMuteFrames, static_cast<int>(std::ceil(
                    m_config.audioSampleRateHz * overFilterTailMs() / 1000.0)));
            }
        }
        if (m_overBlankInFrames > 0 || m_overFlushPending) {
            std::fill(m_i.begin(), m_i.begin() + static_cast<std::ptrdiff_t>(block), 0.0f);
            std::fill(m_q.begin(), m_q.begin() + static_cast<std::ptrdiff_t>(block), 0.0f);
            m_overBlankInFrames = std::max(0, m_overBlankInFrames - static_cast<int>(block));
            m_overBlankedFrames += static_cast<int>(block);
            // A flush refused: the output waits with it.
            if (m_overFlushPending && m_overFlushRetries > 0)
                m_outMuteFrames = std::max(m_outMuteFrames, static_cast<int>(std::ceil(
                    m_config.audioSampleRateHz * overTailMs() / 1000.0)));
        }

        const auto res = m_channel->processIq(m_i, m_q, m_left, m_right);
        // COUNT EVERY OUTCOME, including Ok — the Ok count is the denominator,
        // and "4 engine errors" against "4 engine errors in 5 blocks" are
        // different reports. See WdspProcessTally.h for why Underrun is not
        // summed with the four faults.
        const std::uint64_t seen = m_processTally.record(res);
        if (res != WdspChannel::ProcessResult::Ok) {
            // Faults are logged on a power-of-two schedule (the first of each
            // kind always) so a per-block fault can't flood the thread that
            // paces EP2. Underrun is normal and only counted. Logged after
            // processIq() returns: allocating between its two
            // wdspPortAllocationSequence() reads would cause an AllocationViolation.
            if (res != WdspChannel::ProcessResult::Underrun
                && WdspProcessTally::shouldLog(seen)) {
                qCWarning(lcHl2RxDsp)
                    << "WDSP processIq failed:" << WdspProcessTally::name(res)
                    << "- occurrence" << seen
                    << "on WDSP channel" << m_channel->channelId()
                    << "- this block produces no audio";
            }
            continue;   // Underrun while the pipeline fills, etc. — no output yet
        }

        {
            // ANAN-100D port, unkey test (Hl2Backend's trace reads these).
            float inPk = 0.0f, outPk = 0.0f;
            for (std::size_t n = 0; n < block; ++n)
                inPk = std::max(inPk, std::max(std::abs(m_i[n]), std::abs(m_q[n])));
            for (float v : m_left)
                outPk = std::max(outPk, std::abs(v));
            if (inPk > m_ananInPeak.load(std::memory_order_relaxed))
                m_ananInPeak.store(inPk, std::memory_order_relaxed);
            if (outPk > m_ananOutPeak.load(std::memory_order_relaxed))
                m_ananOutPeak.store(outPk, std::memory_order_relaxed);
            m_ananAgcGainDb.store(static_cast<float>(
                m_channel->meter(WdspChannel::Meter::AgcGain)), std::memory_order_relaxed);
            m_agcVoltsRing[m_agcVoltsPos] = m_channel->agcVolts();
            m_agcVoltsPos = (m_agcVoltsPos + 1) % m_agcVoltsRing.size();
        }
        const std::size_t outN = m_left.size();
        for (std::size_t k = 0; k < outN; ++k) {
            // DC-block on the way out. AM/SAM arrive with the carrier as a DC
            // pedestal that nothing upstream removes — see DcBlocker in the
            // header for why WDSP's levelfade and the symmetric AM passband
            // both leave it in place.
            m_stereo[2 * k] = m_dcBlockL.process(m_left[k]);
            m_stereo[2 * k + 1] = m_dcBlockR.process(m_right[k]);
        }
        if (m_drm)
            applyDrm(outN);
        // While the AGC is held the output is never played (it is our own
        // transmitter at the receive gain), with or without the RX mute.
        if (m_pressBlankFrames > 0) {
            m_pressBlankFrames -= static_cast<int>(outN);
            if (m_pressBlankFrames <= 0) {   // the host never keyed
                m_pressBlankFrames = 0;
                m_pressHold = false;
                applyAgcHold();
            }
        }
        // Build 616: the mute ends when the blanked zeros reach the output --
        // the over has left the pipeline -- and the filters were flushed.
        const float outPk = anan::AnanLatencyMarks::peakOf(m_stereo.data(), m_stereo.size());
        if (m_overWatch && !m_agcTxHeld && !m_audioMuted && m_pressBlankFrames == 0
            && m_outMuteFrames > 0) {
            if (!m_overDropSeen) {
                if (m_overOutPkMax > 1e-3f && outPk < m_overOutPkMax * kOverOutDropRatio
                    && outPk < kOverOutDropAbs)
                    m_overDropSeen = true;
                else
                    m_overOutPkMax = std::max(m_overOutPkMax, outPk);
            }
            if (m_overDropSeen && !m_overFlushPending && m_overBlankInFrames == 0) {
                m_outMuteFrames = std::min(m_outMuteFrames, static_cast<int>(outN));
                m_overWatch = false;
            }
        }
        const bool inOver = m_audioMuted || m_agcTxHeld || m_outMuteFrames > 0
                            || m_pressBlankFrames > 0;
        // Build 592: the hold, for the receiver's NNR / DFNR after the chain.
        if (static_cast<int>(inOver) != m_audioHeldSent) {
            m_audioHeldSent = inOver ? 1 : 0;
            emit audioHoldChanged(inOver);
        }
        // Build 592: a freeze the channel refused at key-down, again.
        if (!m_emnrFrozen && m_agcTxHeld)
            setEmnrFrozen(true);
        // Build 592: NR2 unfrozen when the guard has its own delay left --
        // what enters it then is after the over, and what it holds from
        // before is played out while the output is still muted.
        if (m_emnrFrozen) {
            const int emnrDelayFrames = static_cast<int>(std::ceil(
                (4096.0 - 1024.0) * m_config.audioSampleRateHz / kWdspDspSampleRateHz));
            // Build 601: and only once the filters were emptied -- NR2 must
            // not take in the blanked zeros.
            if (!m_agcTxHeld && m_pressBlankFrames == 0 && !m_audioMuted
                && !m_overFlushPending && m_overBlankInFrames == 0
                && m_outMuteFrames <= emnrDelayFrames + static_cast<int>(outN)) {
                setEmnrFrozen(false);
                // The host's unmute can come after the guard ran out: the
                // output then stays silent while NR2's pipeline refills.
                if (!m_emnrFrozen && m_emnr.run)
                    m_outMuteFrames = std::max(m_outMuteFrames, emnrDelayFrames);
            }
        }
        if (!inOver)
            m_overWatch = false;
        // ANAN fork build 1038 (operator, 09.12, build 1037: "the fade-out
        // does not work"; the 1037 log: the engine saw silence before the
        // interlock -- this output mute cuts first, the mixer's fade gets
        // zeros). The receive audio fades out here at the host's key-down
        // over kKeyFadeMs, raised cosine, then the mute -- the mirror of the
        // fade-in after the over. What leaves the chain at that moment is
        // still from before the over (its filters delay the IQ; the host
        // keys before the radio does). Not at the radio's own PTT edge
        // (pressBlank: our transmitter can already be in it), and a block
        // more than 6 dB above the last block before the over ends the fade
        // at once (the transmitter in it after all).
        std::size_t keepFrames = 0;
        if (inOver && !m_outWasInOver) {
            m_keyFadeDone = 0;
            m_keyFadeTotal = static_cast<std::size_t>(
                std::max(1, m_config.audioSampleRateHz * kKeyFadeMs / 1000));
            m_keyFadeActive = !m_pressHold && m_pressBlankFrames == 0
                              && m_lastOpenOutPk > 0.0f;
            qCInfo(lcHl2RxDsp).noquote() << (m_keyFadeActive
                ? QStringLiteral("RX audio at the key: fading out over %1 ms").arg(kKeyFadeMs)
                : QStringLiteral("RX audio at the key: cut (the radio's own PTT edge, or silence before)"));
        }
        if (inOver && m_keyFadeActive) {
            if (outPk > 2.0f * m_lastOpenOutPk) {
                m_keyFadeActive = false;
                qCInfo(lcHl2RxDsp).noquote()
                    << QStringLiteral("RX audio at the key: fade cut after %1 frames, a block %2 dB above the last before the over")
                           .arg(m_keyFadeDone)
                           .arg(20.0 * std::log10(outPk / m_lastOpenOutPk), 0, 'f', 1);
            } else {
                constexpr float kPi = 3.14159265f;
                for (std::size_t k = 0; k < outN && m_keyFadeDone < m_keyFadeTotal; ++k) {
                    const float x = static_cast<float>(m_keyFadeDone)
                                    / static_cast<float>(m_keyFadeTotal);
                    const float g = 0.5f + 0.5f * std::cos(kPi * x);
                    m_stereo[2 * k] *= g;
                    m_stereo[2 * k + 1] *= g;
                    ++m_keyFadeDone;
                    keepFrames = k + 1;
                }
                if (m_keyFadeDone >= m_keyFadeTotal)
                    m_keyFadeActive = false;
            }
        }
        if (!inOver)
            m_lastOpenOutPk = outPk;
        m_outWasInOver = inOver;
        if (inOver) {
            std::fill(m_stereo.begin() + static_cast<std::ptrdiff_t>(2 * keepFrames),
                      m_stereo.end(), 0.0f);   // the output mute only (1038: after the fade)
            // Build 583: counts down from the AGC release (the unkey), also
            // while the host's mute still holds -- that time is credited.
            if (!m_agcTxHeld && m_pressBlankFrames == 0) {
                m_outMuteFrames = std::max(0, m_outMuteFrames - static_cast<int>(outN));
                if (m_outMuteFrames == 0 && m_restorePending && canPushToChannel()) {
                    // The over has left the chain: AGC and S-meter back at
                    // their pre-over levels (WDSP patches 24, 25).
                    m_restorePending = false;
                    if (m_preOverAgcVolts > 0.0 && !m_channel->setAgcHold(false, m_preOverAgcVolts))
                        qCWarning(lcHl2RxDsp) << "RX AGC restore refused";
                    if (m_preOverSMeterDb > -300.0 && !m_channel->setSMeterAverage(m_preOverSMeterDb))
                        qCWarning(lcHl2RxDsp) << "RX S-meter restore refused";
                    // (The panadapter's average went back earlier, see
                    // m_specRestoreSamples; this is a no-op unless it has not.)
                    if (m_spectrum)
                        m_spectrum->restorePreOver();
                }
            }
        }
        if (m_dipFrames > 0 && m_dipTotalFrames > 0) {
            // Build 209: the NCO-move dip (see ncoMoved()).
            const int fadeDown = m_config.audioSampleRateHz * 3 / 1000;
            const int fadeUp = m_config.audioSampleRateHz * 5 / 1000;
            for (std::size_t k = 0; k < outN && m_dipFrames > 0; ++k, --m_dipFrames) {
                const int done = m_dipTotalFrames - m_dipFrames;   // frames into the dip
                float g = 0.0f;
                if (done < fadeDown)
                    g = 1.0f - static_cast<float>(done) / static_cast<float>(fadeDown);
                else if (m_dipFrames <= fadeUp)
                    g = 1.0f - static_cast<float>(m_dipFrames) / static_cast<float>(fadeUp);
                m_stereo[2 * k] *= g;
                m_stereo[2 * k + 1] *= g;
            }
        }
        if (m_sub) {
            // Build 513: the sub receiver's audio is NOT added to ours any
            // more -- it goes on as its own stream, block for block with
            // ours and just ahead of it (see subAudioReady). What it has not
            // produced yet is silence here and waits for the next block.
            const std::size_t take = std::min(m_stereo.size(), m_subPcm.size()) & ~std::size_t{1};
            m_subOut.assign(m_stereo.size(), 0.0f);
            std::copy(m_subPcm.begin(), m_subPcm.begin() + static_cast<std::ptrdiff_t>(take),
                      m_subOut.begin());
            m_subPcm.erase(m_subPcm.begin(), m_subPcm.begin() + static_cast<std::ptrdiff_t>(take));
            emit subAudioReady(m_subOut);
        }
        emit audioReady(m_stereo);
        // S-meter from WDSP's average signal meter (xmeter `avg`, an EMA of
        // I*I + Q*Q, the RMS quantity S9 is defined in); the peak-hold reads band
        // noise ~11-14 dB high. Not read while muted or during the settle after
        // unmute, because the EMA integrated the muted zeros. The settle counts
        // WDSP blocks, so a stalled stream can't expire it; one reading per
        // DSP-rate block of input. The backend applies its own ballistics.
        if (m_meterTap.tick()) {
            // Computed always (full duplex); published only outside an over
            // -- inside it the meter hears our own transmitter.
            const double sm = m_channel->meter(sMeterPeak() ? WdspChannel::Meter::SignalPeak
                                                            : WdspChannel::Meter::SignalAverage);
            if (!inOver) {
                m_smRing[m_smPos] = sm;
                m_smPos = (m_smPos + 1) % m_smRing.size();
                emit meterUpdate(static_cast<float>(sm));
            }
            // Build 1230: the CTCSS detector, at the same rate (FM applet).
            if ((m_fmTone.squelch || m_fmTone.scan) && m_config.mode == WdspChannel::Mode::Fm) {
                const WdspChannel::FmToneStatus ts = m_channel->fmToneStatus();
                m_fmToneOpen.store(ts.open, std::memory_order_relaxed);
                m_fmToneFrac.store(ts.frac, std::memory_order_relaxed);
                m_fmToneLevel.store(ts.level, std::memory_order_relaxed);
                m_fmToneHeard.store(ts.heardHz, std::memory_order_relaxed);
                m_fmToneValid.store(true, std::memory_order_relaxed);
            } else {
                m_fmToneValid.store(false, std::memory_order_relaxed);
            }
            // Build 590: the NR2 strip, at the same rate.
            if (m_emnr.run && !inOver) {
                const double g = m_channel->emnrGain();
                if (g >= 0.0)
                    emit nr2GainUpdate(static_cast<float>(g));
            }
        }
        // Post-DDC half of §13 item 16's ADC pairing: adcmeter just ran on this
        // block's input. Stored for Hl2Backend::healthSnapshot() to poll. Not
        // while muted: zeros would read as a dead converter, and on HL2 the TX
        // shares the RX port, so the held value's age (kSliceStaleMs) is what
        // stops Hl2AdcPairing.h blaming our own carrier on now. A sentinel gets
        // no timestamp: value and age are stored together or not at all.
        if (!m_audioMuted) {
            const double pk = m_channel->meter(WdspChannel::Meter::AdcPeak);
            if (adcMeterReadingIsReal(pk)) {
                m_adcPeakDbfs.store(static_cast<float>(pk), std::memory_order_relaxed);
                m_adcPeakAtNs.store(steadyNowNs(), std::memory_order_relaxed);
            }
        }
    }

    if (consumed > 0)
        m_iqBuffer.erase(m_iqBuffer.begin(),
                         m_iqBuffer.begin() + static_cast<std::ptrdiff_t>(consumed));
}

}  // namespace AetherSDR::hl2
