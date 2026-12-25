#include "RttyDecoder.h"
#include "DeepRttyEngine.h"
#include "LogManager.h"
#include "Resampler.h"

#include <cstring>
#include <cmath>
#include <algorithm>
#include <chrono>
#include <array>
#include <vector>

namespace AetherSDR {

namespace {
// ANAN fork build 1105: the receive audio (24 kHz, the RTTY pair anywhere in
// the audio band) brought to what DeepRTTY was trained on: 3200 Hz, mark at
// 715 Hz and space at 885 Hz (space above mark). The pair's centre is mixed
// to 0 Hz (complex), the result resampled to 3200 Hz and low-passed to
// +-450 Hz, mirrored when the space lies below the mark in the audio, and
// mixed up to 800 Hz. Worker-local, not thread-safe.
class DeepRttyFrontEnd {
public:
    void configure(int markHz, int shiftHz, bool spaceAbove)
    {
        // spaceAbove: the space tone is the higher one in the receive audio.
        m_centreHz = spaceAbove ? markHz + shiftHz * 0.5 : markHz - shiftHz * 0.5;
        m_mirror = !spaceAbove;
        m_resI = std::make_unique<Resampler>(24000.0, 3200.0);
        m_resQ = std::make_unique<Resampler>(24000.0, 3200.0);
        m_phaseIn = 0.0;
        m_upIndex = 0;
        m_histI.fill(0.0f);
        m_histQ.fill(0.0f);
        m_histPos = 0;
        if (!m_tapsReady) {
            // 63-tap Blackman-windowed sinc, cutoff 450 Hz at 3200 Hz.
            const double fc = 450.0 / 3200.0;
            double sum = 0.0;
            for (int n = 0; n < kTaps; ++n) {
                const double m = n - (kTaps - 1) / 2.0;
                const double sinc = (m == 0.0) ? 2.0 * fc
                    : std::sin(2.0 * 3.14159265358979323846 * fc * m) / (3.14159265358979323846 * m);
                const double w = 0.42 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * n / (kTaps - 1))
                                 + 0.08 * std::cos(4.0 * 3.14159265358979323846 * n / (kTaps - 1));
                m_taps[static_cast<std::size_t>(n)] = static_cast<float>(sinc * w);
                sum += sinc * w;
            }
            for (float& t : m_taps)
                t = static_cast<float>(t / sum);
            m_tapsReady = true;
        }
    }

    // 24 kHz mono in, 3200 Hz model audio appended to out.
    void process(const float* x, int n, std::vector<float>& out)
    {
        if (!m_resI || n <= 0)
            return;
        m_i.resize(static_cast<std::size_t>(n));
        m_q.resize(static_cast<std::size_t>(n));
        const double step = 2.0 * 3.14159265358979323846 * m_centreHz / 24000.0;
        for (int k = 0; k < n; ++k) {
            m_i[static_cast<std::size_t>(k)] = static_cast<float>(x[k] * std::cos(m_phaseIn));
            m_q[static_cast<std::size_t>(k)] = static_cast<float>(-x[k] * std::sin(m_phaseIn));
            m_phaseIn += step;
            if (m_phaseIn > 2.0 * 3.14159265358979323846)
                m_phaseIn -= 2.0 * 3.14159265358979323846;
        }
        const QByteArray bi = m_resI->process(m_i.data(), n);
        const QByteArray bq = m_resQ->process(m_q.data(), n);
        const int count = static_cast<int>(std::min(bi.size(), bq.size()) / static_cast<int>(sizeof(float)));
        const auto* ri = reinterpret_cast<const float*>(bi.constData());
        const auto* rq = reinterpret_cast<const float*>(bq.constData());
        for (int k = 0; k < count; ++k) {
            m_histI[static_cast<std::size_t>(m_histPos)] = ri[k];
            m_histQ[static_cast<std::size_t>(m_histPos)] = rq[k];
            float fi = 0.0f, fq = 0.0f;
            int idx = m_histPos;
            for (int t = 0; t < kTaps; ++t) {
                fi += m_taps[static_cast<std::size_t>(t)] * m_histI[static_cast<std::size_t>(idx)];
                fq += m_taps[static_cast<std::size_t>(t)] * m_histQ[static_cast<std::size_t>(idx)];
                idx = (idx == 0) ? kTaps - 1 : idx - 1;
            }
            m_histPos = (m_histPos + 1) % kTaps;
            if (m_mirror)
                fq = -fq;   // conjugate: the spectrum mirrored about the centre
            // Up to 800 Hz = a quarter of 3200 Hz: e^{j pi/2 k} = 1, j, -1, -j.
            float y = 0.0f;
            switch (m_upIndex) {
            case 0: y = fi; break;
            case 1: y = -fq; break;
            case 2: y = -fi; break;
            default: y = fq; break;
            }
            m_upIndex = (m_upIndex + 1) & 3;
            out.push_back(2.0f * y);
        }
    }

private:
    static constexpr int kTaps = 63;
    double m_centreHz{2040.0};
    bool m_mirror{true};
    double m_phaseIn{0.0};
    int m_upIndex{0};
    std::unique_ptr<Resampler> m_resI, m_resQ;
    std::vector<float> m_i, m_q;
    std::array<float, kTaps> m_taps{};
    bool m_tapsReady{false};
    std::array<float, kTaps> m_histI{}, m_histQ{};
    int m_histPos{0};
};
} // namespace

// Baudot/ITA2 character tables (5-bit code → ASCII)
static const char kBaudotLtrsTable[32] = {
    '\0', 'E', '\n', 'A', ' ', 'S', 'I', 'U',
    '\r', 'D',  'R', 'J', 'N', 'F', 'C', 'K',
     'T', 'Z',  'L', 'W', 'H', 'Y', 'P', 'Q',
     'O', 'B',  'G', '\0', 'M', 'X', 'V', '\0'
};
static const char kBaudotFigsTable[32] = {
    '\0', '3', '\n', '-', ' ', '\a', '8', '7',
    '\r', '$',  '4','\'', ',', '!', ':', '(',
     '5', '"',  ')', '2', '#', '6', '0', '1',
     '9', '?',  '&', '\0', '.', '/', ';', '\0'
};

RttyDecoder::RttyDecoder(QObject* parent)
    : QObject(parent)
{}

RttyDecoder::~RttyDecoder()
{
    stop();
}

void RttyDecoder::start()
{
    if (m_running) {
        return;
    }

    m_running       = true;
    m_paramsChanged = true;

    resetInput();

    auto* worker = QThread::create([this]() { decodeLoop(); });
    worker->setObjectName("RttyDecoder");
    m_workerThread.reset(worker);
    worker->start();

    qCDebug(lcDsp) << "RttyDecoder: started baud=" << m_baudRate.load()
                   << "shift=" << m_shiftHz.load() << "mark=" << m_markFreqHz.load();
}

void RttyDecoder::stop()
{
    if (!m_running) {
        return;
    }
    m_running = false;
    resetInput();
    if (m_workerThread) {
        // The loop has only bounded 240-sample work and a 10 ms idle wait.
        // Join before destroying its ring/filter owner, including during restart.
        m_workerThread->wait();
        m_workerThread.reset();
    }
    qCDebug(lcDsp) << "RttyDecoder: stopped";
}

void RttyDecoder::setDeepEngine(std::shared_ptr<DeepRttyEngine> engine)
{
    std::lock_guard<std::mutex> lock(m_deepMutex);
    m_deepEngine = std::move(engine);
}

void RttyDecoder::setMarkFreqHz(int hz) {
    if (m_markFreqHz.load() == hz) return;
    m_markFreqHz = hz; m_paramsChanged = true;
}
void RttyDecoder::setShiftHz(int hz) {
    if (m_shiftHz.load() == hz) return;
    m_shiftHz = hz; m_paramsChanged = true;
}
void RttyDecoder::setBaudRate(float baud) {
    if (m_baudRate.load() == baud) return;
    m_baudRate = baud; m_paramsChanged = true;
}
void RttyDecoder::setReversePolarity(bool r) {
    if (m_reverse.load() == r) return;
    m_reverse = r; m_paramsChanged = true;
}

void RttyDecoder::feedAudio(const QByteArray& pcm24kStereoFloat)
{
    if (!m_running || pcm24kStereoFloat.size() % (2 * sizeof(float)) != 0
        || pcm24kStereoFloat.size() > kRingCapacity * 2) {
        return;
    }

    const auto* src = reinterpret_cast<const float*>(pcm24kStereoFloat.constData());
    const int frames = pcm24kStereoFloat.size() / (2 * static_cast<int>(sizeof(float)));

    QByteArray mono(frames * static_cast<int>(sizeof(float)), Qt::Uninitialized);
    auto* dst = reinterpret_cast<float*>(mono.data());
    for (int i = 0; i < frames; ++i) {
        if (!std::isfinite(src[2 * i]) || !std::isfinite(src[2 * i + 1])) {
            resetInput();
            return;
        }
        dst[i] = src[2 * i] * 0.5f + src[2 * i + 1] * 0.5f;
    }
    appendMono(mono, {}, false, false);
}

void RttyDecoder::appendMono(const QByteArray& mono, const PcmEpochLease& source,
                             bool typed, bool discontinuity)
{
    QMutexLocker lock(&m_bufMutex);
    if (!m_running || (typed && !source.current())) {
        return;
    }
    if (discontinuity || typed != m_typedSource
        || (typed && source.stream() != m_source.stream())
        || (typed && m_ringBuf.size() + mono.size() > kRingCapacity)) {
        ++m_inputGeneration;
        m_ringBuf.clear();
        queueResetStats(m_inputGeneration.load());
    }
    m_source = source;
    m_typedSource = typed;
    m_ringBuf.append(mono);
    // The legacy byte API keeps its trim-oldest backlog policy, as CwDecoder's
    // does; typed RX overflow is a source discontinuity and retires state above.
    if (!typed && m_ringBuf.size() > kRingCapacity) {
        m_ringBuf.remove(0, m_ringBuf.size() - kRingCapacity);
    }
}

void RttyDecoder::feedPcmBlock(const DecoderPcmBlock& block)
{
    if (!m_running || !block.current() || block.samples.size() > PcmFrame::kMaxFrames) {
        return;
    }
    for (float sample : block.samples) {
        if (!std::isfinite(sample)) {
            resetInput();
            return;
        }
    }
    appendMono(QByteArray(reinterpret_cast<const char*>(block.samples.constData()),
                         block.samples.size() * sizeof(float)),
               block.source, true, block.discontinuity);
}

void RttyDecoder::resetInput()
{
    QMutexLocker lock(&m_bufMutex);
    ++m_inputGeneration;
    m_ringBuf.clear();
    m_source = {};
    m_typedSource = false;
    queueResetStats(m_inputGeneration.load());
}

void RttyDecoder::queueResetStats(quint64 generation)
{
    // Post while the ring lock is held so this precedes any new worker result.
    // Queued delivery also keeps UI callbacks outside the buffer lock and avoids
    // reentrant destruction during start/stop or the source-reset operation.
    QMetaObject::invokeMethod(this, [this, generation] {
        if (m_inputGeneration.load() == generation) {
            emit statsUpdated(0.5f, 0.5f, 0.0f, false);
        }
    }, Qt::QueuedConnection);
}

// ── Filter design ────────────────────────────────────────────────────────────

RttyDecoder::BiquadCoeffs
RttyDecoder::designBandpass(double centerHz, double bwHz, double sampleRate)
{
    const double w0    = 2.0 * M_PI * centerHz / sampleRate;
    const double alpha = std::sin(w0) * bwHz / (2.0 * centerHz);
    const double a0    = 1.0 + alpha;
    BiquadCoeffs c;
    c.b0 =  alpha / a0;
    c.b1 =  0.0;
    c.b2 = -alpha / a0;
    c.a1 = -2.0 * std::cos(w0) / a0;
    c.a2 = (1.0 - alpha) / a0;
    return c;
}

double RttyDecoder::processBiquad(BiquadCoeffs& c, BiquadState& s, double x)
{
    double y = c.b0 * x + c.b1 * s.x1 + c.b2 * s.x2
             - c.a1 * s.y1 - c.a2 * s.y2;
    s.x2 = s.x1; s.x1 = x;
    s.y2 = s.y1; s.y1 = y;
    return y;
}

void RttyDecoder::recalcFilterCoeffs()
{
    const double markHz  = m_markFreqHz.load();
    const double shift   = m_shiftHz.load();
    const double baud    = m_baudRate.load();
    // Rev=false: space below mark (standard HF RTTY in USB)
    // Rev=true:  space above mark (LSB, or reversed polarity signal)
    const double spaceHz = m_reverse.load() ? markHz + shift : markHz - shift;
    const double bw      = baud * 3.0;  // 3× baud: selectivity vs. fast tracking

    m_markCoeffs  = designBandpass(markHz,  bw, kSampleRate);
    m_spaceCoeffs = designBandpass(spaceHz, bw, kSampleRate);
    m_markState   = {};
    m_spaceState  = {};
    m_markEnv     = 0;
    m_spaceEnv    = 0;

    qCDebug(lcDsp) << "RttyDecoder: mark=" << markHz << "space=" << spaceHz
                   << "bw=" << bw << "baud=" << baud << "rev=" << m_reverse.load();
}

// ── Baudot ───────────────────────────────────────────────────────────────────

char RttyDecoder::baudotToAscii(int code, bool figs)
{
    if (code < 0 || code > 31) return '\0';
    return figs ? kBaudotFigsTable[code] : kBaudotLtrsTable[code];
}

// ── Decode loop (worker thread) ───────────────────────────────────────────────

bool RttyDecoder::scopeSnapshot(int n, std::vector<float>& audio, std::vector<float>& mark,
                                std::vector<float>& space) const
{
    std::lock_guard<std::mutex> lock(m_scopeMutex);
    n = std::min(n, m_scopeFill);
    if (n <= 0 || m_scopeAudio.empty())
        return false;
    audio.resize(n);
    mark.resize(n);
    space.resize(n);
    int p = (m_scopePos - n + kScopeSamples) % kScopeSamples;
    for (int k = 0; k < n; ++k) {
        audio[k] = m_scopeAudio[p];
        mark[k] = m_scopeMark[p];
        space[k] = m_scopeSpace[p];
        p = (p + 1) % kScopeSamples;
    }
    return true;
}

void RttyDecoder::decodeLoop()
{
    constexpr int kChunkSamples = 240;  // 10 ms at 24 kHz
    constexpr int kChunkBytes   = kChunkSamples * static_cast<int>(sizeof(float));

    // Envelope time constant: 0.3/baud gives crossover in ~0.2 bit periods,
    // fast enough for start-bit detection while still smoothing carrier ripple.
    auto calcEnvAlpha = [](double baud) {
        return 1.0 - std::exp(-baud / (kSampleRate * 0.3));
    };

    // Schmitt trigger hysteresis: a 10% band prevents chattering at the
    // mark/space boundary when the signal is near equal amplitude.
    constexpr double kHyst = 0.10;

    double baud        = m_baudRate.load();
    double envAlpha    = calcEnvAlpha(baud);
    int    statsTick   = 0;

    // Decoder state machine
    int    prevBit     = 1;  // idle = mark
    int    curBit      = 1;
    bool   inChar      = false;
    int    bitCount    = 0;
    int    shiftReg    = 0;
    bool   figsMode    = false;
    double bitClock    = 0.0;
    double samplesPerBit = kSampleRate / baud;
    quint64 workerGeneration = m_inputGeneration.load();

    // Build 1105: DeepRTTY, worker-local.
    DeepRttyFrontEnd deepFront;
    std::shared_ptr<DeepRttyEngine> deepEngine;
    std::unique_ptr<DeepRttyStream> deepStream;
    DeepRttyIta2 deepIta2;
    std::vector<float> deepAudio;
    int deepMark = -1;
    int deepShift = -1;
    bool deepReverse = false;
    bool deepReset = true;
    int deepHop = -1;                       // build 1142: the stream's step (ms)
    auto deepTimingAt = std::chrono::steady_clock::now();

    while (m_running) {
        if (m_paramsChanged.exchange(false)) {
            recalcFilterCoeffs();
            baud          = m_baudRate.load();
            envAlpha      = calcEnvAlpha(baud);
            samplesPerBit = kSampleRate / baud;
            // Reset bit-level state but preserve figsMode: the LTRS/FIGS
            // shift is session state set by received codes, not a filter
            // parameter, so a baud/mark change mid-stream shouldn't flip
            // the character set back to LTRS unexpectedly.
            inChar   = false;
            bitCount = 0;
            shiftReg = 0;
            prevBit  = 1;
            curBit   = 1;
            bitClock = 0.0;
            deepReset = true;   // build 1105
        }

        QByteArray chunk;
        quint64 generation = 0;
        PcmEpochLease source;
        bool typed = false;
        {
            QMutexLocker lock(&m_bufMutex);
            if (m_ringBuf.size() < kChunkBytes) {
                lock.unlock();
                QThread::msleep(10);
                continue;
            }
            chunk = m_ringBuf.left(kChunkBytes);
            m_ringBuf.remove(0, kChunkBytes);
            generation = m_inputGeneration.load();
            source = m_source;
            typed = m_typedSource;
        }

        if (workerGeneration != generation) {
            workerGeneration = generation;
            recalcFilterCoeffs();
            prevBit = curBit = 1;
            inChar = false;
            bitCount = shiftReg = statsTick = 0;
            figsMode = false;
            bitClock = 0.0;
            deepReset = true;   // build 1105
        }
        const auto current = [this, generation, source, typed] {
            return m_running && m_inputGeneration.load() == generation
                && (!typed || source.current());
        };
        if (!current()) {
            continue;
        }

        const auto* samples = reinterpret_cast<const float*>(chunk.constData());

        // Build 1105: DeepRTTY decodes the text where it applies (45.45 Bd,
        // 170 Hz shift, model loaded); the classic path below then only keeps
        // the mark/space statistics.
        bool deepNow = false;
        if (m_deepWanted.load()) {
            std::shared_ptr<DeepRttyEngine> engine;
            {
                std::lock_guard<std::mutex> lock(m_deepMutex);
                engine = m_deepEngine;
            }
            const int mark = m_markFreqHz.load();
            const int shift = m_shiftHz.load();
            const bool reverse = m_reverse.load();
            if (engine && engine->isLoaded() && shift == DeepRttyEngine::kShiftHz
                && std::abs(baud - DeepRttyEngine::kBaud) < 0.1) {
                const int hopMs = m_deepHopMs.load();
                if (deepReset || engine != deepEngine || !deepStream || mark != deepMark
                    || shift != deepShift || reverse != deepReverse || hopMs != deepHop) {
                    deepStream.reset();   // before the engine it refers to
                    deepEngine = engine;
                    deepStream = std::make_unique<DeepRttyStream>(*deepEngine, hopMs / 1000.0);
                    if (hopMs != deepHop)
                        qCInfo(lcDsp) << "RttyDecoder: DeepRTTY windows every" << hopMs << "ms";
                    deepHop = hopMs;
                    deepIta2.reset();
                    // Rev off: the space lies below the mark in the audio.
                    deepFront.configure(mark, shift, reverse);
                    deepMark = mark;
                    deepShift = shift;
                    deepReverse = reverse;
                    deepReset = false;
                }
                deepNow = true;
            }
        }
        if (!deepNow && deepStream) {
            deepStream.reset();
            deepEngine.reset();
            deepReset = true;
        }
        if (m_deepActive.exchange(deepNow) != deepNow) {
            qCInfo(lcDsp) << "RttyDecoder:" << (deepNow ? "DeepRTTY decodes" : "classic decoder decodes");
        }
        if (deepNow) {
            deepAudio.clear();
            deepFront.process(samples, kChunkSamples, deepAudio);
            const auto tokens = deepStream->push(deepAudio.data(), static_cast<int>(deepAudio.size()));
            // Build 1142: what the model costs, once a minute.
            if (std::chrono::steady_clock::now() - deepTimingAt >= std::chrono::seconds(60)) {
                deepTimingAt = std::chrono::steady_clock::now();
                int runs = 0;
                double meanMs = 0.0, maxMs = 0.0;
                deepStream->takeTiming(runs, meanMs, maxMs);
                if (runs > 0)
                    qCInfo(lcDsp).nospace() << "RttyDecoder: DeepRTTY " << runs << " windows in the last minute (every "
                                            << deepHop << " ms), model " << meanMs << " ms mean, " << maxMs << " ms longest";
            }
            for (const auto& token : tokens) {
                const std::string text = deepIta2.decode({token});
                for (char ch : text) {
                    const QString one(QChar::fromLatin1(ch));
                    const float conf = token.score;
                    QMetaObject::invokeMethod(this, [this, current, one, conf] {
                        if (current()) {
                            emit textDecoded(one, conf);
                        }
                    }, Qt::QueuedConnection);
                }
            }
        }

        // Build 1141: the tuning scope's copy of this chunk (filled below).
        const bool scope = m_scopeWanted.load(std::memory_order_relaxed);
        float scopeMark[kChunkSamples];
        float scopeSpace[kChunkSamples];
        int scopeN = 0;

        for (int i = 0; i < kChunkSamples; ++i) {
            if (!current()) {
                break;
            }
            const double x = samples[i];

            // Bandpass + envelope
            const double markOut  = processBiquad(m_markCoeffs,  m_markState,  x);
            const double spaceOut = processBiquad(m_spaceCoeffs, m_spaceState, x);
            if (scope) {
                scopeMark[scopeN] = static_cast<float>(markOut);
                scopeSpace[scopeN] = static_cast<float>(spaceOut);
                ++scopeN;
            }
            m_markEnv  += envAlpha * (std::abs(markOut)  - m_markEnv);
            m_spaceEnv += envAlpha * (std::abs(spaceOut) - m_spaceEnv);

            // Schmitt trigger: hysteresis prevents chattering at the boundary
            if (m_markEnv  > m_spaceEnv * (1.0 + kHyst))  curBit = 1;
            else if (m_spaceEnv > m_markEnv * (1.0 + kHyst))  curBit = 0;
            // else: keep curBit

            // Start-bit detection: falling edge (mark→space) while idle
            if (!inChar && prevBit == 1 && curBit == 0) {
                inChar      = true;
                bitCount    = 0;
                shiftReg    = 0;
                // Sample the first data bit 1.5 bit periods after this edge.
                // The +1/spb compensates for the increment at the end of this loop.
                bitClock = -(0.5 - 1.0 / samplesPerBit);
            } else if (inChar) {
                // Gentle clock correction on transitions: pull the clock
                // toward the expected zero-crossing (25% per edge).
                if (curBit != prevBit) {
                    double frac = bitClock;
                    if (frac > 0.5) frac -= 1.0;
                    bitClock -= frac * 0.25;
                }
            }

            prevBit   = curBit;
            bitClock += 1.0 / samplesPerBit;

            // Clock tick — sample a bit
            if (inChar && bitClock >= 1.0) {
                bitClock -= 1.0;

                if (bitCount < 5) {
                    shiftReg |= (curBit << bitCount);
                    ++bitCount;
                } else {
                    // Stop bit — must be mark; discard character if not
                    inChar = false;
                    if (curBit == 1) {
                        if (shiftReg == kBaudotLtrs) {
                            figsMode = false;
                        } else if (shiftReg == kBaudotFigs) {
                            figsMode = true;
                        } else if (shiftReg != kBaudotNull) {
                            char ch = baudotToAscii(shiftReg, figsMode);
                            if (!deepNow && ch != '\0' && ch != '\a') {   // build 1105
                                const double total = m_markEnv + m_spaceEnv;
                                float conf = 0.5f;
                                if (total > 1e-8)
                                    conf = static_cast<float>(
                                        std::max(m_markEnv, m_spaceEnv) / total);
                                const QString text(QChar::fromLatin1(ch));
                                QMetaObject::invokeMethod(this, [this, current, text, conf] {
                                    if (current()) {
                                        emit textDecoded(text, conf);
                                    }
                                }, Qt::QueuedConnection);
                            }
                        }
                    }
                }
            }
        }
        if (scope && scopeN > 0) {
            std::lock_guard<std::mutex> lock(m_scopeMutex);
            if (static_cast<int>(m_scopeAudio.size()) != kScopeSamples) {
                m_scopeAudio.assign(kScopeSamples, 0.0f);
                m_scopeMark.assign(kScopeSamples, 0.0f);
                m_scopeSpace.assign(kScopeSamples, 0.0f);
                m_scopePos = m_scopeFill = 0;
            }
            for (int k = 0; k < scopeN; ++k) {
                m_scopeAudio[m_scopePos] = samples[k];
                m_scopeMark[m_scopePos] = scopeMark[k];
                m_scopeSpace[m_scopePos] = scopeSpace[k];
                m_scopePos = (m_scopePos + 1) % kScopeSamples;
            }
            m_scopeFill = std::min(kScopeSamples, m_scopeFill + scopeN);
        }

        // Emit stats ~2× per second
        statsTick += kChunkSamples;
        if (statsTick >= 12000) {
            statsTick = 0;
            const double total = m_markEnv + m_spaceEnv;
            float markLevel  = 0.5f;
            float spaceLevel = 0.5f;
            float snrDb      = 0.0f;
            bool  locked     = false;
            if (total > 1e-8) {
                markLevel  = static_cast<float>(m_markEnv  / total);
                spaceLevel = static_cast<float>(m_spaceEnv / total);
                const double ratio = std::max(m_markEnv, m_spaceEnv) / total;
                snrDb  = static_cast<float>(10.0 * std::log10(ratio / (1.0 - ratio + 1e-12)));
                locked = snrDb > 3.0f;
            }
            QMetaObject::invokeMethod(this,
                [this, current, markLevel, spaceLevel, snrDb, locked] {
                    if (current()) {
                        emit statsUpdated(markLevel, spaceLevel, snrDb, locked);
                    }
                }, Qt::QueuedConnection);
        }
    }
}

} // namespace AetherSDR
