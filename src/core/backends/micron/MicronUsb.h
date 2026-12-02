#pragma once

// MicronSDR branch, element 1: the USB transport of the Micron-TRX (N7DDC).
//
// Operator, 30.11: "a new branch for a new device -- MicronSDR, a transceiver
// on USB. Take the code of MicronSDR_64, everything is done there. The USB
// work is more time critical, so the thread layout, the buffer sizes, all must
// be exactly as it is done there. Start with one receiver with the sound
// through the sound card."
//
// This is MicronSDR's MicronTrx (SdrPlugin/MicronTrx/MicronTrx.h/.cpp, protocol
// "Micron-TRX protocol description" 1.0.5) for the receiver: the same FTDI
// start, the same reader thread and read size, the same rings and queues, the
// same UCP exchange, the same band scope frame assembly, the same RX0
// resampler. Left out for now (later elements): RX1, TX0, CW, the codec
// (CDA / CDC / CDR), PureSignal, the remote mode, the SDR-Micron receiver
// model.
//
// The device: an FTDI FT232H in synchronous FIFO mode, opened by its
// description "SDR-Micron". The FTDI D2XX library (ftd2xx.dll /
// libftd2xx.so) is loaded at run time: no FTDI headers or import libraries are
// needed to build.
//
// Threads (as in MicronSDR):
//   owner thread  open(), pause(), close(), setFrequencies(), setBs0() ...
//   own thread    run(): TimeCriticalPriority; blocking FT_Read of 1024 bytes
//                 (~2.2 ms of the stream), packets parsed, RX0 IQ into a ring
//                 of 65536, band scope frames into a queue of 16
//   consumer      readRx0() (MicronSDR: the sound card callback; the adaptive
//                 resampler clocks the device samples to the sound card) or
//                 popRx0() (the samples as they came); getBs0Frame()
//
// The packets (big-endian, each after the preamble 55 x 7, D5):
//   RX0  508 bytes, 82 IQ pairs 24 bit, after every one the device sends a
//        UCP (64 bytes: its settings and state); our UCP is the device's one
//        with our settings applied (the first one received gives the
//        defaults); SCP (16 bytes) enables the streams.
//   BS0  508 bytes, 13 packets = one band scope frame of 4096 12-bit log bins
//        (7 packets / 2048 bins at 48 kHz with a period under 100 ms).

#include "MicronIqRing.h"

#include <QElapsedTimer>
#include <QLibrary>
#include <QList>
#include <QMutex>
#include <QString>
#include <QThread>

#include <atomic>
#include <deque>
#include <vector>

namespace AetherSDR::micron {

class MicronUsb : public QThread {
    Q_OBJECT

public:
    explicit MicronUsb(QObject* parent = nullptr);
    ~MicronUsb() override;

    // ---------- owner thread ----------
    // Open the device (or resume it after pause()) and start RX0 at 48 kHz and
    // the band scope. *info: the device text, or why it failed.
    bool open(QString* info);
    void pause();                 // streams off, the device stays open: the next open() is fast
    void close();                 // streams off, the device released
    bool isOpen() const { return m_hDev != nullptr; }
    // RX0 (the receiver) and the band scope centre, Hz; one UCP. A negative
    // frequency: the device runs at |f| and the result is mirrored.
    void setFrequencies(qint64 rx0Hz, qint64 bs0Hz);
    void setRx0Freq(qint64 hz);
    // UCP 34 attenuator 0..31 dB, UCP 36 LNA. Any thread.
    void setAttLna(int attDb, bool lna);
    // What the device reports it uses (UCP 34 / 36) and since when (monoMs);
    // *att = -1 before the first UCP. Any thread.
    void attEcho(int* att, bool* lna, qint64* sinceMs) const
    {
        const int v = m_echoAttLna.load();
        *att = (v < 0) ? -1 : (v & 0xFF);
        *lna = (v >= 0) && (v & 0x100);
        *sinceMs = m_echoAttMs.load();
    }
    bool adcClipNow() const { return m_adcClip && m_running; }   // CLIP byte of the last RX0
    QString deviceText() const;   // "<description>   S/N <serial>   F/W <version>"

    // Build 921: the Micron-TRX devices present, without opening them (D2XX
    // device list): the serial of each FTDI device described "SDR-Micron", and
    // whether another program has it open. Empty when ftd2xx is missing. Any
    // thread; the library is loaded once and kept.
    struct Present {
        QString serial;
        bool opened{false};
    };
    static QList<Present> probe();

    // ---------- band scope (BS0) ----------
    // Rate codes: 0 = 48, 1 = 96, 2 = 192, 3 = 384, 4 = 768, 5 = 1536 kHz.
    enum { BS0_RATES = 6, BS0_BINS = 4096 };
    // Build 944: the panorama's rate codes -- the band scope's 0..5, and 6:
    // 3072 kHz (bs0SpanHz(6)), two 1536 kHz frames side by side put together
    // by MicronTransport (8192 bins).
    enum { PAN_RATES = 7, PAN_WIDE_RATE = 6 };
    // Build 946 (operator, 1.12: "a dip in the middle -- cut ~100 kHz off
    // each frame before joining"): the band scope's edge rolls off, so the
    // halves overlap and each gives up its inner 267 bins (100.1 kHz at
    // 375 Hz) at the joint: the 3072 kHz panorama is 2 x 3829 bins =
    // 2871.75 kHz (panSpanHz).
    enum { PAN_WIDE_CUT_BINS = 267 };
    static int panSpanHz(int rate)
    {
        return rate == PAN_WIDE_RATE ? 2 * (BS0_BINS - PAN_WIDE_CUT_BINS) * (bs0SpanHz(PAN_WIDE_RATE - 1) / BS0_BINS)
                                     : bs0SpanHz(rate);
    }
    void setBs0(qint64 centerHz, int rate);   // any thread
    // UCP 41: 0 = 100 ms, 1 = 50 ms, 2 = 25 ms (at low rates the device is
    // slower: 48 kHz ~92 ms, 96 kHz >= 50 ms, 192 kHz >= 28 ms).
    void setBs0Period(int code);
    static int bs0PeriodMs(int code) { return code <= 0 ? 100 : (code == 1 ? 50 : 25); }
    // Build 934: the complete frames dropped after the device reports a new
    // band scope centre / rate (they may hold the old settings); 1 as in
    // MicronSDR, 0..8 (the WB window's sweep sets it). Any thread.
    void setBs0SkipOnChange(int frames) { m_bs0SkipOnChange.store(frames < 0 ? 0 : (frames > 8 ? 8 : frames)); }
    // Build 934: UCP 38, the receive band-pass filters bypassed (the WB
    // window's BPF Bypass). Until the first call the device's default stays.
    // Any thread.
    void setBpfBypass(bool on);
    // Build 945 (operator, 1.12, from the FPGA code: "set the frequency in
    // advance and no frame need be dropped -- send the new frequency as soon
    // as packet PN 0 of a frame comes: PN 0 leaves only once the frame is
    // computed, its capture ended 5-7 ms before, a change no longer touches
    // it"). The 3072 kHz panorama's two halves: the band scope alternates
    // between c0 and c1 (rate), the next one sent by the reader thread at
    // every frame's PN 0; each frame is marked with the settings the device
    // reported at its PN 0 (in force during its capture), no frame is
    // dropped for the change (one, once, when the alternation starts).
    // rate < 0: off (the band scope stays where it is; setBs0 moves it).
    // Any thread.
    void setBs0Alternate(qint64 c0, qint64 c1, int rate);

    // Build 938 (operator, 1.12: "the main receiver is not touched at all;
    // the WB window takes the second receiver at 1536 kHz and the FFT is ours
    // then"): RX1 for the WB window. Any thread.
    //   setRx1         SCP byte 12 (enable) and UCP 40 (rate code 0..5);
    //   setRx1Freq     UCP 22..25;
    //   setUsbTransfer the FTDI USB request size and the read size (bytes,
    //                  1024 .. 65536; 1024 as MicronSDR), set by the reader
    //                  thread at its next read -- RX1 at 1536 kHz is ~9.5 MB/s;
    //   armRx1Capture  take `count` RX1 samples once the device reports
    //                  freqHz / rate in its UCP (waitEcho; else at once), the
    //                  first `settle` of them dropped; rx1Captured() then, and
    //                  takeRx1Capture() hands them over (I, Q, 1.0 = 0 dBFS).
    void setRx1(bool on, int rate);
    void setRx1Freq(qint64 hz);
    void setUsbTransfer(int bytes);
    void armRx1Capture(qint64 freqHz, int rate, int settle, int count, bool waitEcho);
    void disarmRx1Capture();
    bool takeRx1Capture(std::vector<float>& i, std::vector<float>& q, qint64* freqHz);
    quint64 rx1SeqLostTotal() const { return m_rx1SeqLostTotal.load(); }
    static int bs0SpanHz(int rate) { return 48000 << rate; }
    // The bins are in the FPGA scale: the noise floor at the same place at
    // every rate. True dBFS = value + bs0HonestOffsetDb(rate) (protocol: +3 * rate).
    static float bs0HonestOffsetDb(int rate) { return 3.0f * static_cast<float>(rate); }
    // The same monotonic clock in every thread, ms.
    static qint64 monoMs() { QElapsedTimer t; t.start(); return t.msecsSinceReference(); }

    struct Bs0Frame {
        std::vector<float> db;    // 4096 bins, low to high frequency, FPGA scale
        qint64 centerHz{0};
        int rate{-1};
        quint32 no{0};            // frame counter, 0 = no frame yet
        qint64 timeMs{0};         // when its last packet came (monoMs)
        bool mirrored{false};     // negative centre: the bins reversed, centerHz negative
        bool half{false};         // sent as 2048 bins: db[] still 4096 (every bin twice),
                                  // the true centre = centerHz - span / 8192
        int att{-1};              // attenuator / LNA the device reported while it was made
        bool lna{false};
    };
    // The oldest frame not taken yet (none is lost while the reader is slower
    // than the device, up to 16 queued). Any thread.
    bool getBs0Frame(Bs0Frame* dst, quint32* lastNo);
    // The last frame received at the given rate (to fill the screen while a
    // new rate starts). Any thread.
    bool getCachedBs0Frame(int rate, Bs0Frame* dst);

    // ---------- RX0 samples ----------
    // MicronSDR's consumer (its sound card callback): always writes 'count'
    // samples (zeros without data); the device clock is resampled to the
    // caller's by a PI loop on the ring fill. Returns the real samples.
    int readRx0(float* pI, float* pQ, int count);
    // The ring as it is, for a consumer clocked by the device itself: up to
    // 'max' samples (I, Q as the device sends them; a negative RX0 frequency:
    // Q negated). Returns the count taken.
    int popRx0(float* pI, float* pQ, int max);
    unsigned rx0Available() const { return m_rx0Ring.available(); }
    // The RX0 ring: the wanted fill of readRx0 is 2 * block + margin (samples).
    // The margin covers the USB bursts and the PC's timing jitter.
    void setRxMargin(int samples);
    int rxMargin() const { return m_rxMarginSmp.load(); }
    int rxFillSamples() const { return m_stFill.load(); }
    unsigned rxUnderrunsTotal() const { return m_stUnderrunsTotal.load(); }
    // Build 921: rx0Data() is emitted once until the consumer calls this (one
    // queued event per drain, not one per USB read). Call it BEFORE popRx0().
    void ackRx0Data() { m_rx0Notified.store(false, std::memory_order_release); }
    // Build 921: cumulative counters since open() (the link readouts).
    quint64 rx0PacketsTotal() const { return m_rx0PacketsTotal.load(); }
    quint64 rxBytesTotal() const { return m_rxBytesTotal.load(); }
    quint64 seqLostTotal() const { return m_seqLostTotal.load(); }

signals:
    void deviceInfo(QString text);          // after the first UCP (the firmware)
    void linkState(bool up, QString info);  // the connection lost (reader thread)
    void rx0Data();                         // RX0 samples went into the ring (reader thread)
    void rx1Captured();                     // build 938: an RX1 capture is ready (reader thread)

protected:
    void run() override;

private:
    // ---------- FTDI D2XX, loaded at run time ----------
    using FT_HANDLE = void*;
    using FT_STATUS = quint32;
#if defined(Q_OS_WIN) && !defined(Q_OS_WIN64)
#define MICRON_FTCALL __stdcall
#else
#define MICRON_FTCALL
#endif
    typedef FT_STATUS (MICRON_FTCALL* tOpenEx)(void*, quint32, FT_HANDLE*);
    typedef FT_STATUS (MICRON_FTCALL* tClose)(FT_HANDLE);
    typedef FT_STATUS (MICRON_FTCALL* tRead)(FT_HANDLE, void*, quint32, quint32*);
    typedef FT_STATUS (MICRON_FTCALL* tWrite)(FT_HANDLE, void*, quint32, quint32*);
    typedef FT_STATUS (MICRON_FTCALL* tSetBitMode)(FT_HANDLE, unsigned char, unsigned char);
    typedef FT_STATUS (MICRON_FTCALL* tSetTimeouts)(FT_HANDLE, quint32, quint32);
    typedef FT_STATUS (MICRON_FTCALL* tSetLatencyTimer)(FT_HANDLE, unsigned char);
    typedef FT_STATUS (MICRON_FTCALL* tSetUSBParameters)(FT_HANDLE, quint32, quint32);
    typedef FT_STATUS (MICRON_FTCALL* tGetQueueStatus)(FT_HANDLE, quint32*);
    typedef FT_STATUS (MICRON_FTCALL* tPurge)(FT_HANDLE, quint32);
    typedef FT_STATUS (MICRON_FTCALL* tGetDeviceInfo)(FT_HANDLE, quint32*, quint32*, char*, char*, void*);

    QLibrary m_ftLib;
    tOpenEx m_ftOpenEx{nullptr};
    tClose m_ftClose{nullptr};
    tRead m_ftRead{nullptr};
    tWrite m_ftWrite{nullptr};
    tSetBitMode m_ftSetBitMode{nullptr};
    tSetTimeouts m_ftSetTimeouts{nullptr};
    tSetLatencyTimer m_ftSetLatencyTimer{nullptr};
    tSetUSBParameters m_ftSetUSBParameters{nullptr};
    tGetQueueStatus m_ftGetQueueStatus{nullptr};
    tPurge m_ftPurge{nullptr};
    tGetDeviceInfo m_ftGetDeviceInfo{nullptr};
    bool loadD2xx(QString* err);

    FT_HANDLE m_hDev{nullptr};
    QMutex m_ftMutex;             // serialises every call on m_hDev
    bool usbWrite(const unsigned char* data, int len);
    bool initDevice(FT_HANDLE* ph, QString* info);
    void linkLost();

    // ---------- protocol ----------
    void sendScp(bool rx0);
    void sendUcp();               // the device's UCP with our settings applied
    void parse();
    void onRx0(const unsigned char* p);
    void onBs0(const unsigned char* p);
    void onUcp(const unsigned char* p);
    void onRx1(const unsigned char* p);      // build 938

    std::vector<unsigned char> m_inBuf;   // reader thread only

    mutable QMutex m_ctrlMutex;   // guards m_ctrl .. m_fw
    unsigned char m_ctrl[64];     // UCP to the device; the defaults from its first UCP
    bool m_gotDefaults{false};
    qint64 m_rx0Freq{1800000};    // |frequency|
    std::atomic<bool> m_rx0Mirror{false};   // frequency < 0: the device at |f|, Q negated
    int m_attDb{0};
    bool m_lnaOn{false};
    bool m_attSet{false};         // false: the device's defaults stay
    qint64 m_bs0Freq{1800000};    // requested |centre|
    bool m_bs0MirrorReq{false};   // requested centre < 0
    int m_bs0Rate{3};
    int m_bs0Period{0};
    bool m_bpfBypass{false};      // build 934: UCP 38
    bool m_bpfBypassSet{false};   // false: the device's default stays
    std::atomic<int> m_bs0SkipOnChange{1};   // build 934
    // Build 938: RX1 (m_ctrlMutex) and its echo / capture.
    bool m_rx1On{false};
    int m_rx1Rate{5};
    qint64 m_rx1Freq{0};
    qint64 m_echoRx1Freq{-1};                // reader thread
    int m_echoRx1Rate{-1};                   // reader thread
    int m_rx1LastSeq{-1};                    // reader thread
    std::atomic<quint64> m_rx1SeqLostTotal{0};
    std::atomic<int> m_usbXferReq{0};        // 0: no change asked
    std::atomic<int> m_readChunk{1024};
    std::atomic<bool> m_capArmedFlag{false}; // the reader's quick test
    QMutex m_capMutex;
    bool m_capArmed{false};
    bool m_capReady{false};
    bool m_capWaitEcho{true};
    qint64 m_capFreq{0};
    int m_capRate{5};
    int m_capSettle{0};
    int m_capSkipped{0};
    int m_capCount{0};
    std::vector<float> m_capI, m_capQ;
    QString m_devInfo;            // "<description>   S/N <serial>"
    QString m_fw;                 // the firmware from the first UCP

    std::atomic<bool> m_running{false};
    // The streams are on (open / resume), not paused: the link watchdog
    // (no data for 3 s) runs only then.
    std::atomic<bool> m_streaming{false};

    // ---------- BS0 band scope (reader thread unless noted) ----------
    std::vector<unsigned char> m_bs0Raw;  // the frame being assembled (6144 bytes)
    int m_bs0Sn{-1};
    unsigned m_bs0Mask{0};        // packets received (bit = PN)
    bool m_bs0Half{false};        // the frame being assembled has 2048 bins
    // Settings the device really uses, from its UCP. After a change the frame
    // being assembled and the next complete one are dropped.
    qint64 m_echoBs0Freq{0};
    int m_echoBs0Rate{-1};
    bool m_echoBs0Mirror{false};
    int m_bs0SkipFrames{0};
    // Build 945: the alternation (m_ctrlMutex) and the frame's mark taken at
    // its PN 0 (reader thread).
    bool m_altOn{false};
    qint64 m_altC[2]{0, 0};
    int m_altRate{5};
    int m_altNext{0};
    std::atomic<bool> m_altFlag{false};
    std::atomic<bool> m_altFresh{false};
    std::atomic<int> m_bs0SkipReq{0};
    bool m_bs0TagValid{false};
    qint64 m_bs0TagFreq{0};
    int m_bs0TagRate{-1};
    int m_echoAtt{-1};
    bool m_echoLna{false};
    std::atomic<int> m_echoAttLna{-1};    // att | lna << 8, -1 = not known
    std::atomic<qint64> m_echoAttMs{0};
    QMutex m_bs0Mutex;            // guards m_bs0Queue, m_bs0Last, m_bs0Cache, m_bs0FrameNo
    std::deque<Bs0Frame> m_bs0Queue;
    Bs0Frame m_bs0Last;
    Bs0Frame m_bs0Cache[BS0_RATES];
    quint32 m_bs0FrameNo{0};

    // ---------- RX0 samples ----------
    MicronIqRing m_rx0Ring{65536};
    std::atomic<bool> m_adcClip{false};
    int m_lastSeq{-1};            // reader thread
    std::atomic<bool> m_seqReset{false};

    // ---------- adaptive resampler (the readRx0 caller's thread) ----------
    // The device and the sound card have independent 48 kHz clocks: a
    // polyphase windowed-sinc interpolator with a variable ratio, set by a PI
    // loop on the ring fill.
    void resetResampler();
    std::vector<float> m_firTab;      // (PHASES + 1) x TAPS
    std::vector<float> m_firDiff;     // firTab[p + 1] - firTab[p]
    std::vector<float> m_lbI, m_lbQ;  // local input buffer with the filter history
    int m_lbLen{0};
    double m_rsPos{0.0};
    double m_rsRatio{1.0};
    double m_rsInteg{0.0};            // the clock mismatch estimate (kept across restarts)
    double m_rsErrLp{0.0};
    double m_rsErrLp2{0.0};
    double m_rsTargetAdj{0.0};
    std::atomic<qint64> m_lastArrivalUs{0};   // the last USB data (reader thread)
    std::atomic<unsigned> m_totalIn{0};       // RX0 samples received (wraps)
    // Acquisition: the clock mismatch measured over 15 s after the start (the
    // slope of received against played) and loaded into the loop.
    bool m_acqActive{false};
    unsigned m_acqIn0{0};
    double m_acqVirt0{0.0};
    double m_acqOut{0.0};
    double m_acqN{0.0}, m_acqSx{0.0}, m_acqSy{0.0}, m_acqSxx{0.0}, m_acqSxy{0.0};
    bool m_prefilling{true};

    // ---------- statistics (logged by the reader thread every 5 s) ----------
    std::atomic<unsigned> m_stRx0Packets{0}, m_stSeqLost{0}, m_stLostSync{0}, m_stRingFull{0},
        m_stUnderruns{0}, m_stDropped{0}, m_stClip{0};
    std::atomic<float> m_stPpm{0.0f};
    std::atomic<int> m_stFill{0}, m_stTarget{0};
    std::atomic<unsigned> m_stUnderrunsTotal{0};
    std::atomic<int> m_rxMarginSmp{1536};     // see setRxMargin()
    std::atomic<bool> m_rxResync{false};
    std::atomic<unsigned> m_stBs0Frames{0}, m_stBs0Broken{0}, m_stBs0Skipped{0};
    std::atomic<float> m_stAcqPpm{0.0f};
    std::atomic<bool> m_stAcqNew{false};
    std::atomic<qint64> m_stMaxGapUs{0};
    std::atomic<bool> m_rx0Notified{false};
    std::atomic<quint64> m_rx0PacketsTotal{0}, m_rxBytesTotal{0}, m_seqLostTotal{0};
};

} // namespace AetherSDR::micron
