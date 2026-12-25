#pragma once

#include "DecoderPcmAdapter.h"

#include <QObject>
#include <QByteArray>
#include <QMutex>
#include <QThread>

#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <vector>

namespace AetherSDR {

class DeepRttyEngine;   // ANAN fork build 1105

// Client-side RTTY (Baudot/ITA2) decoder using mark/space bandpass filters.
// Runs decoding on its existing worker thread. Production RX supplies mono
// fixed24 blocks from DecoderAudioModel, retaining source revocation through
// queued text/stat delivery. The byte API remains a stereo24 compatibility path.
//
// Usage:
//   decoder.start();
//   connect(&audio, &DecoderAudioModel::pcmReady, &decoder, &RttyDecoder::feedPcmBlock);
//   connect(&decoder, &RttyDecoder::textDecoded, panel, &PanadapterApplet::appendRttyText);

class RttyDecoder : public QObject {
    Q_OBJECT

public:
    explicit RttyDecoder(QObject* parent = nullptr);
    ~RttyDecoder() override;

    void start();
    void stop();
    bool isRunning() const { return m_running; }

    int   markFreqHz()     const { return m_markFreqHz; }
    int   shiftHz()        const { return m_shiftHz; }
    float baudRate()       const { return m_baudRate; }
    bool  reversePolarity() const { return m_reverse; }

    // ANAN fork build 1105: the neural decoder. With an engine set (loaded)
    // and wanted, text at 45.45 Bd / 170 Hz comes from DeepRTTY; the classic
    // decoder keeps the tuning statistics and decodes everything else.
    // Any thread.
    void setDeepEngine(std::shared_ptr<DeepRttyEngine> engine);
    void setDeepWanted(bool on) { m_deepWanted.store(on); }
    // ANAN fork build 1142: the step between DeepRTTY's windows (ms).
    void setDeepHopMs(int ms) { m_deepHopMs.store(ms); }
    bool deepActive() const { return m_deepActive.load(); }

    // ANAN fork build 1141: the tuning scope (RttyScopeWindow) -- while it is
    // wanted the worker keeps the last kScopeSamples of the audio it decodes
    // and of its mark and space filters' outputs (24 kHz). scopeSnapshot()
    // copies the newest n of each (false: none yet). Any thread.
    static constexpr int kScopeSamples = 8192;
    void setScopeWanted(bool on) { m_scopeWanted.store(on); }
    bool scopeSnapshot(int n, std::vector<float>& audio, std::vector<float>& mark,
                       std::vector<float>& space) const;

public slots:
    void feedAudio(const QByteArray& pcm24kStereoFloat);
    void feedPcmBlock(const AetherSDR::DecoderPcmBlock& block);
    void resetInput();

    void setMarkFreqHz(int hz);
    void setShiftHz(int hz);
    void setBaudRate(float baud);
    void setReversePolarity(bool rev);

signals:
    // confidence: 0.5 = weak, 1.0 = perfect (mark/space ratio during character)
    void textDecoded(const QString& text, float confidence);

    // markLevel/spaceLevel are fractional envelope strengths (0–1, sum ≈ 1).
    // snrDb > 3 typically means locked.
    void statsUpdated(float markLevel, float spaceLevel, float snrDb, bool locked);

private:
    void queueResetStats(quint64 generation);
    void appendMono(const QByteArray& mono, const PcmEpochLease& source, bool typed,
                    bool discontinuity);
    void decodeLoop();
    void recalcFilterCoeffs();

    struct BiquadState  { double x1{}, x2{}, y1{}, y2{}; };
    struct BiquadCoeffs { double b0{}, b1{}, b2{}, a1{}, a2{}; };

    static BiquadCoeffs designBandpass(double centerHz, double bwHz, double sampleRate);
    static double processBiquad(BiquadCoeffs& c, BiquadState& s, double x);

    static char baudotToAscii(int code, bool figs);

    static constexpr double kSampleRate  = 24000.0;
    static constexpr int    kBaudotLtrs  = 0x1F;
    static constexpr int    kBaudotFigs  = 0x1B;
    static constexpr int    kBaudotNull  = 0x00;
    static constexpr int    kRingCapacity = static_cast<int>(kSampleRate) * sizeof(float) * 4; // 4 s mono

    std::unique_ptr<QThread> m_workerThread;
    QMutex     m_bufMutex;
    QByteArray m_ringBuf;
    PcmEpochLease m_source; // protected together with the ring buffer
    bool m_typedSource = false;
    std::atomic<quint64> m_inputGeneration{0};

    std::atomic<bool>  m_running{false};
    std::atomic<bool>  m_paramsChanged{false};

    std::atomic<int>   m_markFreqHz{2125};
    std::atomic<int>   m_shiftHz{170};
    std::atomic<float> m_baudRate{45.45f};
    std::atomic<bool>  m_reverse{false};

    // Build 1105: DeepRTTY.
    std::mutex m_deepMutex;
    std::shared_ptr<DeepRttyEngine> m_deepEngine;
    std::atomic<bool> m_deepWanted{false};
    std::atomic<bool> m_deepActive{false};
    std::atomic<int> m_deepHopMs{1000};   // build 1142

    // Build 1141: the scope's rings (m_scopeMutex), written by the worker.
    std::atomic<bool> m_scopeWanted{false};
    mutable std::mutex m_scopeMutex;
    std::vector<float> m_scopeAudio, m_scopeMark, m_scopeSpace;
    int m_scopePos = 0;      // the next write
    int m_scopeFill = 0;     // samples held (up to kScopeSamples)

    // Filter state (worker thread only — no atomic needed)
    BiquadCoeffs m_markCoeffs;
    BiquadCoeffs m_spaceCoeffs;
    BiquadState  m_markState;
    BiquadState  m_spaceState;
    double       m_markEnv{};
    double       m_spaceEnv{};
};

} // namespace AetherSDR
