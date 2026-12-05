#pragma once

// MicronSDR branch, build 921 (element 2: the connection, one receiver with
// the sound through the sound card).
//
// Hl2Backend runs every radio through one transport object, built once in its
// constructor (anan::P2Transport, openHPSDR Protocol 2), and in places reaches
// past the MetisClient interface into P2Transport itself. So the Micron-TRX
// does not get a transport of its own beside it: this class IS a P2Transport
// (every one of those places stays valid) and, while the Micron mode is set
// (setMicronMode(), at connect), takes the MetisClient calls itself and runs
// the device through MicronUsb. Without the Micron mode every call goes to
// P2Transport unchanged -- the ANAN is not touched.
//
// The Micron mode (operator, 30.11: the sound "as on the ANAN"):
//   start()           MicronUsb::open(): RX0 at 48 kHz, its band scope;
//   RX0 samples       MicronUsb's reader thread fills its ring and posts one
//                     rx0Data(); here, on the transport's (I/O) thread, the
//                     ring is drained into one block per post and emitted as
//                     iqBlocksReady -- the ANAN's receiver chain, the audio
//                     mixer and AudioEngine take it from there as they take
//                     the ANAN's;
//   the wire's sign   the HPSDR wire puts signals above the NCO at negative
//                     frequency (Hl2RxDsp::processIqBlock); the Micron sends
//                     I + jQ upright (MicronSDR's receiver takes it as it is),
//                     so the block is conjugated here;
//   setRxFrequencyHz  build 925: the band scope's centre (receiver 1's "NCO",
//                     the panadapter's captured band); RX0 is tuned apart, to
//                     the slice (setMicronRx0Hz), so the panorama moves and
//                     zooms without touching the sound;
//   band scope        build 925: the device's FFT frames (BS0, every 25 ms)
//                     to Hl2Backend (micronScopeFrame), which makes the
//                     panadapter and the waterfall of them;
//   setLnaGainDb      build 981: not used in the Micron mode any more;
//   setAdcAttenuation the attenuator, UCP 34, 0..31 dB -- ADC 0's value, as
//                     Hl2Backend sends the ANAN's (ananPushAttenuators: the
//                     manual setting, AUTO ATT, the own-noise capture);
//   the rest          not done yet (one receiver, no TX): ignored.

#include "core/backends/anan/P2Transport.h"

#include <QElapsedTimer>
#include <QList>
#include <QString>

#include <atomic>
#include <complex>
#include <vector>

namespace AetherSDR::micron {

class MicronUsb;

class MicronTransport : public anan::P2Transport {
    Q_OBJECT

public:
    explicit MicronTransport(QObject* parent = nullptr);
    ~MicronTransport() override;

    // Set at connect, before start() (any thread). false: the ANAN.
    void setMicronMode(bool on) noexcept { m_micron.store(on, std::memory_order_release); }
    [[nodiscard]] bool micronMode() const noexcept { return m_micron.load(std::memory_order_acquire); }
    // Why the last start() failed in the Micron mode (I/O thread, read after
    // the blocking start()).
    [[nodiscard]] QString lastError() const { return m_lastError; }

    // Build 925: RX0 (the receiver) and the band scope (centre, rate code
    // 0..5 = 48 .. 1536 kHz), Hz as the device takes them. I/O thread.
    Q_INVOKABLE void setMicronRx0Hz(std::uint32_t hz);
    Q_INVOKABLE void setMicronScope(std::uint32_t centerHz, int rate);

    // Build 934 (operator, 30.11: the WB window on the Micron). There is no
    // stream of the whole range: the band scope is retuned at 1536 kHz from
    // one part of [loHz, hiHz] to the next and the parts come back on
    // micronWbSegment, to be put together by the window. While the sweep runs
    // the band scope frames do not go to the panadapter (it stands still) and
    // the panadapter's band scope requests are kept for the end; RX0 (the
    // sound) is not touched. The timings are the operator's fields:
    //   periodCode  UCP 41 during the sweep (0 = 100, 1 = 50, 2 = 25 ms)
    //   skipFrames  complete frames dropped after the device takes a new
    //               centre (MicronUsb::setBs0SkipOnChange)
    //   settleMs    and frames that came sooner than this after the retune
    //   avgFrames   frames averaged (power) for one part
    //   cutPct      each part's edges left out, % of 1536 kHz per side
    // I/O thread (queued from the window).
    Q_INVOKABLE void setMicronSweep(bool on, double loHz, double hiHz, int periodCode,
                                    int skipFrames, int settleMs, int avgFrames, int cutPct);
    // The WB window's calls by name: on the Micron the BPF bypass is UCP 38
    // (any mask but 0 = on); the ANAN's wideband stream does not exist there.
    Q_INVOKABLE void setWbBypass(int adcMask);
    // Build 981 (operator, 05.12: "for the Micron branch, hook up the
    // attenuator automatic, the AGC and the overload indicator, the same
    // sequence as on the ANAN"). Hl2Backend drives the ANAN's per-ADC
    // attenuators by this name (ananPushAttenuators); the Micron has one ADC,
    // so ADC 0's value is its attenuator. Kept across sessions (start() sends
    // it), as P2Transport keeps the ANAN's; without the Micron mode the call
    // goes on to P2Transport. I/O thread (queued by name).
    Q_INVOKABLE void setAdcAttenuation(int adc, int db);
    // Build 981: whether the device reported ADC CLIP since the last call
    // (MicronUsb::takeClipLatch), as P2Transport::takeDisplayOverload's bit 0;
    // 0 without the Micron mode. Any thread.
    [[nodiscard]] unsigned takeMicronOverload();
    // Build 936: whether the sweep's frame holding the panadapter's band goes
    // to the panadapter (build 935); the WB window's "Pan" box.
    Q_INVOKABLE void setMicronSweepPanFeed(bool on);
    // Build 938 (operator, 1.12: "the main panorama is slow and not averaged
    // during the sweep; leave the main receiver alone, take the second one at
    // 1536 kHz for WB, the FFT is ours then"): the WB window from RX1. The
    // band scope and RX0 are not touched -- the panadapter goes on as it is.
    // RX1 is tuned from part to part of [loHz, hiHz] (each 1 / rate wide less
    // the edge cut), `settle` samples dropped after the device reports the
    // new frequency, then avg x fftSize samples taken, windowed (Blackman-
    // Harris), FFT'd and averaged in power; the parts go out on
    // micronWbSegment as in the band scope sweep. rate: code 0..5 (5 =
    // 1536 kHz); usbXfer: MicronUsb::setUsbTransfer while it runs; flags: bit
    // 0 = wait for the device's echo of the frequency, bit 1 = the spectrum
    // reversed. I/O thread (queued from the window).
    Q_INVOKABLE void setMicronWbRx1(bool on, double loHz, double hiHz, int rate, int fftSize,
                                    int settle, int avg, int cutPct, int usbXfer, int flags);
    Q_INVOKABLE void setWideband(int adcMask, int updateMs);

    [[nodiscard]] std::uint32_t heldReceiverMask() const noexcept override;
    QList<Discovered> discover(int timeoutMs = 2000,
                               const QHostAddress& broadcast = QHostAddress::Broadcast,
                               quint16 port = anan::kRadioPort) override;

    bool start(const hl2::MetisClient::Params& params) override;
    void stop() override;

    void setRxFrequencyHz(std::uint32_t hz) override;
    void setRxFrequencyHz(int rxIndex, std::uint32_t hz) override;
    void setSampleRate(hl2::SampleRate rate) override;
    void setReceiverCount(int count) override;
    void setLnaGainDb(int db) override;
    void setBandFilter(int ocFilterByte) override;
    void setDitherRandomBits(bool dither, bool random) override;
    void setLocalCodec(bool present) override;
    void submitSpeakerAudio(const QByteArray& interleavedInt16) override;
    void clearSpeakerAudio() override;
    void setCl1RefClock(bool externalRef) override;
    void setAtuTuneRequest(bool request) override;
    void setIoBoardTxFrequencyHz(quint64 hz) override;
    void requestPipelineReset() override;
    bool requestRegister(int addr, quint32 data, bool subsystemRead = false) override;
    void requestIoBoardStatus() override;
    void setBandscopeEnabled(bool on) override;
    void requestBandscopeFrame() override;

    void setMox(bool keyed, const TxCoordinator::Operation& operation) override;
    void setCwMox(bool keyed, const TxCoordinator::Operation& operation) override;
    void setTxFrequencyHz(std::uint32_t hz) override;
    void setTxDriveLevel(int level) override;
    void setCwKeyDown(bool down, const TxCoordinator::Operation& operation) override;
    void queueHostCwText(const std::vector<std::pair<bool, int>>& units, int wpm, int hangMs,
                         const TxCoordinator::Operation& operation) override;
    void abortHostCwText() override;
    void clearCwKeying() override;
    void queueTxIq(std::span<const std::complex<float>> iq,
                   const TxCoordinator::Context& context) override;
    void flushTxIq() override;
    void setTxTestTone(double offsetHz, double amplitude,
                       const TxCoordinator::Operation& operation) override;

signals:
    // Build 925: one band scope frame -- 4096 bins low to high (the FPGA
    // scale), its centre (device Hz, the 2048-bin and mirror offsets applied)
    // and width, its rate code.
    void micronScopeFrame(const QList<float>& db, double centerHz, double spanHz, int rate);
    // Build 934: one part of the WB sweep -- dBFS per 375 Hz bin (true dBFS,
    // protocol 3.2), the first bin's frequency, the bin width; sweepEnd: the
    // last part of the range (the next one starts it again).
    void micronWbSegment(const QList<float>& dbfs, double firstBinHz, double binHz, bool sweepEnd);
    // Build 936 (operator, 1.12: "the sweep seems slower now"): one pass --
    // its parts, how long it took, the frames left out (of other settings /
    // sooner than the settle time) and how often it started again.
    void micronWbSweepStats(int parts, int ms, int staleFrames, int earlyFrames, int restarts);
    // Build 938: one RX1 pass -- its parts, time, the RX1 packets lost on the
    // way (sequence gaps) and the parts taken again after 500 ms without a
    // capture.
    void micronWbRx1Stats(int parts, int ms, int lostPackets, int timeouts);

private:
    void drainRx0();
    void drainScope();                       // I/O thread, one per rx0Data()
    void onUsbLinkState(bool up, const QString& info);
    void publishCounters();
    void sweepTune();                        // build 934: the band scope to the current part
    void rx1Arm();                           // build 938: RX1 to the current part, a capture armed
    void onRx1Captured();                    // build 938
    void freeRx1Fft();
    bool buildSweepParts();                  // from m_sweepLo/Hi/CutPct and m_scopeHz
    void sweepFollowScope();                 // build 935: the panadapter's centre moved
    // One band scope frame during the sweep (centre as the device took it).
    void sweepFrame(const std::vector<float>& db, qint64 centerHz, int rate, qint64 timeMs);

    MicronUsb* m_usb{nullptr};
    std::atomic<bool> m_micron{false};
    bool m_up{false};                      // linkUp emitted for this session
    QString m_lastError;
    std::uint32_t m_rx0Hz{0};
    std::uint32_t m_scopeHz{0};
    int m_scopeRate{3};                    // 384 kHz at the start (MicronSDR)
    int m_micronAtt{-1};                   // build 981: ADC 0's attenuation, dB (-1: none sent yet)
    QElapsedTimer m_counterClock;          // the link readouts, once a second
    std::vector<float> m_i, m_q;
    std::vector<std::vector<std::complex<float>>> m_blocks;

    // Build 934: the WB sweep.
    struct SweepPart {
        double lo{0.0}, hi{0.0};             // the part's useful band, Hz
        qint64 centerHz{0};                  // the band scope's centre for it
    };
    bool m_sweepOn{false};
    bool m_sweepFeedPan{true};               // build 936
    qint64 m_sweepPassStartMs{0};            // build 936: the pass statistics
    int m_sweepStale{0};
    int m_sweepEarly{0};
    int m_sweepRestarts{0};
    qint64 m_sweepStatsLogMs{0};
    std::vector<SweepPart> m_sweepParts;
    std::size_t m_sweepIdx{0};
    int m_sweepPeriod{2};
    int m_sweepSkip{1};
    int m_sweepSettleMs{0};
    int m_sweepAvg{1};
    double m_sweepLo{0.0}, m_sweepHi{0.0};
    int m_sweepCutPct{0};
    std::uint32_t m_sweepAnchorHz{0};        // build 935: the centre the parts are counted from

    // Build 938: the WB window from RX1.
    bool m_rx1On{false};
    int m_rx1Rate{5};
    int m_rx1Fft{4096};
    int m_rx1Settle{1024};
    int m_rx1Avg{4};
    bool m_rx1WaitEcho{true};
    bool m_rx1Invert{false};
    std::vector<SweepPart> m_rx1Parts;
    std::size_t m_rx1Idx{0};
    qint64 m_rx1ArmMs{0};
    qint64 m_rx1PassStartMs{0};
    quint64 m_rx1LostAtPass{0};
    int m_rx1Timeouts{0};
    qint64 m_rx1TimeoutLogMs{0};
    std::vector<float> m_rx1I, m_rx1Q;
    std::vector<double> m_rx1Win, m_rx1Pow;
    void* m_fftIn{nullptr};                  // fftw_complex[m_fftN]
    void* m_fftOut{nullptr};
    void* m_fftPlan{nullptr};
    int m_fftN{0};
    qint64 m_sweepTunedMs{0};
    int m_sweepGot{0};
    std::vector<double> m_sweepAcc;          // power, 4096 bins
};

} // namespace AetherSDR::micron
