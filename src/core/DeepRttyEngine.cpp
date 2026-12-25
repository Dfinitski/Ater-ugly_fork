// ANAN fork build 1105. A C++ port of examples/python/rtty_stream.py from
// e04/DeepRTTY (commit 9cc243b7, MIT licence, Copyright (c) 2026 e04); see the
// header for the model contract.
#include "DeepRttyEngine.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#ifdef _WIN32
#include <filesystem>
#endif

namespace AetherSDR {

namespace {
constexpr double kPi = 3.14159265358979323846;

// model.onnx.json normalisation constants.
constexpr double kNoiseQuantile        = 0.25;
constexpr double kSilentRefQuantile    = 0.9;
constexpr double kSilentRelativeLevel  = 0.01;
constexpr double kRayleighFactor       = 0.7585276164409321;
constexpr double kNoiseMinRelToPeak    = 0.001;
constexpr double kNoiseMin             = 0.00001;

// rtty_stream.py StreamConfig defaults.
constexpr double kHopSeconds       = 4.0;
constexpr double kEdgeGuardSeconds = 0.5;
constexpr double kCharacterBits    = 1.0 + 5.0 + 1.5;

// The n-th smallest of v (numpy.partition semantics), v is reordered.
double orderStat(std::vector<double>& v, std::size_t n)
{
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(n), v.end());
    return v[n];
}
} // namespace

DeepRttyEngine::DeepRttyEngine()
#ifdef HAVE_ONNX
    : m_env(ORT_LOGGING_LEVEL_WARNING, "AetherSDR-DeepRTTY")
    , m_memInfo(Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault))
#endif
{
#ifdef HAVE_ONNX
    m_sessionOpts.SetIntraOpNumThreads(1);
    m_sessionOpts.SetGraphOptimizationLevel(ORT_ENABLE_ALL);
#endif
}

DeepRttyEngine::~DeepRttyEngine() = default;

bool DeepRttyEngine::loadModel(const std::string& utf8Path)
{
#ifdef HAVE_ONNX
    try {
#ifdef _WIN32
        const std::wstring wpath =
            std::filesystem::path(std::u8string(utf8Path.begin(), utf8Path.end())).wstring();
        m_session = std::make_unique<Ort::Session>(m_env, wpath.c_str(), m_sessionOpts);
#else
        m_session = std::make_unique<Ort::Session>(m_env, utf8Path.c_str(), m_sessionOpts);
#endif
        m_loaded = true;
        return true;
    } catch (const Ort::Exception& ex) {
        std::fprintf(stderr, "DeepRttyEngine: failed to load model '%s': %s\n",
                     utf8Path.c_str(), ex.what());
        m_loaded = false;
        return false;
    }
#else
    (void)utf8Path;
    return false;
#endif
}

// audio_to_spectrogram(): torch.stft(center=True, pad_mode='reflect') with a
// periodic Hann of 96 centred in 256, magnitude of bins 52..76, then the
// noise_q25_active_log1p normalisation.
std::vector<float> DeepRttyEngine::spectrogram(const float* audio, int samples, int* frames)
{
    *frames = 0;
    const int half = kFftLength / 2;
    if (!audio || samples <= half)
        return {};

    // Reflect padding (numpy "reflect": the edge sample is not repeated).
    std::vector<float> padded(static_cast<std::size_t>(samples + kFftLength));
    for (int i = 0; i < half; ++i)
        padded[static_cast<std::size_t>(i)] = audio[half - i];
    std::copy(audio, audio + samples, padded.begin() + half);
    for (int j = 0; j < half; ++j)
        padded[static_cast<std::size_t>(half + samples + j)] = audio[samples - 2 - j];

    const int nFrames = (samples + kHopLength) / kHopLength;   // ceil((N + 1) / hop)
    const int winOffset = (kFftLength - kWinLength) / 2;

    // The window and the 25 needed DFT bins over the window's support only.
    static const auto tables = [] {
        struct T {
            std::array<double, kWinLength> win{};
            std::array<std::array<double, kWinLength>, kFreqBins> cosT{}, sinT{};
        } t;
        for (int n = 0; n < kWinLength; ++n)
            t.win[static_cast<std::size_t>(n)] = 0.5 - 0.5 * std::cos(2.0 * kPi * n / kWinLength);
        for (int k = 0; k < kFreqBins; ++k) {
            for (int n = 0; n < kWinLength; ++n) {
                const double ang = 2.0 * kPi * (kStartBin + k)
                                   * (n + (kFftLength - kWinLength) / 2) / kFftLength;
                t.cosT[static_cast<std::size_t>(k)][static_cast<std::size_t>(n)] = std::cos(ang);
                t.sinT[static_cast<std::size_t>(k)][static_cast<std::size_t>(n)] = std::sin(ang);
            }
        }
        return t;
    }();

    std::vector<double> mag(static_cast<std::size_t>(nFrames) * kFreqBins);
    std::array<double, kWinLength> seg{};
    double peak = 0.0;
    for (int f = 0; f < nFrames; ++f) {
        const float* src = padded.data() + static_cast<std::size_t>(f) * kHopLength + winOffset;
        for (int n = 0; n < kWinLength; ++n)
            seg[static_cast<std::size_t>(n)] = src[n] * tables.win[static_cast<std::size_t>(n)];
        for (int k = 0; k < kFreqBins; ++k) {
            double re = 0.0, im = 0.0;
            const auto& c = tables.cosT[static_cast<std::size_t>(k)];
            const auto& s = tables.sinT[static_cast<std::size_t>(k)];
            for (int n = 0; n < kWinLength; ++n) {
                re += seg[static_cast<std::size_t>(n)] * c[static_cast<std::size_t>(n)];
                im -= seg[static_cast<std::size_t>(n)] * s[static_cast<std::size_t>(n)];
            }
            const double m = static_cast<double>(static_cast<float>(std::sqrt(re * re + im * im)));
            mag[static_cast<std::size_t>(f) * kFreqBins + k] = m;
            peak = std::max(peak, m);
        }
    }

    // Per-frame level: the 25 % quantile of the frame's bins.
    const auto frameRank = static_cast<std::size_t>(std::floor(kNoiseQuantile * (kFreqBins - 1)));
    std::vector<double> frameLevels(static_cast<std::size_t>(nFrames));
    std::vector<double> row(kFreqBins);
    for (int f = 0; f < nFrames; ++f) {
        std::copy(mag.begin() + static_cast<std::ptrdiff_t>(f) * kFreqBins,
                  mag.begin() + static_cast<std::ptrdiff_t>(f + 1) * kFreqBins, row.begin());
        frameLevels[static_cast<std::size_t>(f)] = orderStat(row, frameRank);
    }
    std::vector<double> levelsCopy = frameLevels;
    const auto refRank = static_cast<std::size_t>(std::floor(kSilentRefQuantile * (nFrames - 1)));
    const double reference = orderStat(levelsCopy, refRank);

    std::vector<double> noiseSource;
    noiseSource.reserve(mag.size());
    for (int f = 0; f < nFrames; ++f) {
        if (frameLevels[static_cast<std::size_t>(f)] >= reference * kSilentRelativeLevel) {
            noiseSource.insert(noiseSource.end(),
                               mag.begin() + static_cast<std::ptrdiff_t>(f) * kFreqBins,
                               mag.begin() + static_cast<std::ptrdiff_t>(f + 1) * kFreqBins);
        }
    }
    if (noiseSource.empty())
        noiseSource = mag;
    const auto rank = static_cast<std::size_t>(std::floor(kNoiseQuantile * (noiseSource.size() - 1)));
    const double q25 = orderStat(noiseSource, rank);
    const double noiseLevel = std::max({q25 / kRayleighFactor, peak * kNoiseMinRelToPeak, kNoiseMin});

    std::vector<float> out(mag.size());
    for (std::size_t i = 0; i < mag.size(); ++i)
        out[i] = static_cast<float>(std::log1p(mag[i] / noiseLevel));
    *frames = nFrames;
    return out;
}

std::vector<DeepRttyEngine::Token> DeepRttyEngine::decodeWindow(const float* audio, int samples,
                                                                std::int64_t start) const
{
    std::vector<Token> tokens;
#ifdef HAVE_ONNX
    if (!m_loaded || !m_session)
        return tokens;
    int specFrames = 0;
    std::vector<float> spec = spectrogram(audio, samples, &specFrames);
    if (specFrames <= 0)
        return tokens;
    try {
        const std::array<int64_t, 4> shape{1, 1, specFrames, kFreqBins};
        Ort::Value input = Ort::Value::CreateTensor<float>(
            m_memInfo, spec.data(), spec.size(), shape.data(), shape.size());
        const char* inputNames[]  = {"spectrogram"};
        const char* outputNames[] = {"log_probs"};
        auto outputs = m_session->Run(Ort::RunOptions{nullptr},
                                      inputNames, &input, 1, outputNames, 1);
        if (outputs.empty() || !outputs[0].IsTensor())
            return tokens;
        const auto info = outputs[0].GetTensorTypeAndShapeInfo();
        const auto oshape = info.GetShape();
        if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || oshape.size() != 3
            || oshape[0] != 1 || oshape[2] != kNumClasses || oshape[1] <= 0
            || info.GetElementCount() != static_cast<size_t>(oshape[1]) * kNumClasses) {
            std::fprintf(stderr, "DeepRttyEngine: log_probs is not float32 [1, T, %d]\n", kNumClasses);
            return tokens;
        }
        const int T = static_cast<int>(oshape[1]);
        const float* lp = outputs[0].GetTensorData<float>();

        // ctc_greedy_tokens(): runs of equal argmax (blank runs included);
        // each non-blank run gives one token at the run's centre frame with
        // the run's peak posterior.
        std::vector<int> path(static_cast<std::size_t>(T));
        std::vector<float> best(static_cast<std::size_t>(T));
        for (int t = 0; t < T; ++t) {
            const float* r = lp + static_cast<std::size_t>(t) * kNumClasses;
            int bi = 0;
            for (int c = 1; c < kNumClasses; ++c)
                if (r[c] > r[bi]) bi = c;
            path[static_cast<std::size_t>(t)] = bi;
            best[static_cast<std::size_t>(t)] = r[bi];
        }
        int t = 0;
        while (t < T) {
            int u = t;
            float peakLp = best[static_cast<std::size_t>(t)];
            while (u + 1 < T && path[static_cast<std::size_t>(u + 1)] == path[static_cast<std::size_t>(t)]) {
                ++u;
                peakLp = std::max(peakLp, best[static_cast<std::size_t>(u)]);
            }
            const int code = path[static_cast<std::size_t>(t)];
            if (code != kBlankIndex) {
                const double centre = (t + u) * 0.5;   // (start + stop - 1) / 2
                const auto at = static_cast<std::int64_t>(std::nearbyint(centre * kOutputHop));
                tokens.push_back({start + at, code, static_cast<float>(std::exp(static_cast<double>(peakLp)))});
            }
            t = u + 1;
        }
    } catch (const Ort::Exception& ex) {
        std::fprintf(stderr, "DeepRttyEngine: inference error: %s\n", ex.what());
        tokens.clear();
    }
#else
    (void)audio;
    (void)samples;
    (void)start;
#endif
    return tokens;
}

// ---------------------------------------------------------------------------

DeepRttyStream::DeepRttyStream(const DeepRttyEngine& engine, double hopSeconds)
    : m_engine(engine)
{
    const int rate = DeepRttyEngine::kSampleRate;
    const int outHop = DeepRttyEngine::kOutputHop;
    // Build 1142: the step given (on the output-frame grid), never more than
    // the reference's 4 s and never so much that the windows stop overlapping
    // past the two edge guards.
    const double hop = std::clamp(hopSeconds, 0.25, kHopSeconds);
    m_hop = std::max(outHop, static_cast<int>(std::lround(hop * rate / outHop)) * outHop);
    m_edgeGuard = static_cast<int>(std::lround(kEdgeGuardSeconds * rate));
    const double character = kCharacterBits / DeepRttyEngine::kBaud * rate;
    m_tolerance = 0.45 * character;
}

void DeepRttyStream::takeTiming(int& runs, double& meanMs, double& maxMs)
{
    runs = m_runs;
    meanMs = m_runs ? m_runMsSum / m_runs : 0.0;
    maxMs = m_runMsMax;
    m_runs = 0;
    m_runMsSum = m_runMsMax = 0.0;
}

void DeepRttyStream::reset()
{
    m_buffer.clear();
    m_bufferStart = 0;
    m_nextWindow = 0;
    m_pending.clear();
    m_pendingReliableEnd = 0.0;
    m_cutoff = 0.0;
    m_haveCutoff = false;
    m_windows = 0;
}

std::vector<DeepRttyEngine::Token> DeepRttyStream::push(const float* audio, int samples)
{
    std::vector<DeepRttyEngine::Token> committed;
    if (audio && samples > 0)
        m_buffer.insert(m_buffer.end(), audio, audio + samples);
    const int window = DeepRttyEngine::kWindowSamples;
    while (m_nextWindow + window <= m_bufferStart + static_cast<std::int64_t>(m_buffer.size())) {
        const auto offset = static_cast<std::size_t>(m_nextWindow - m_bufferStart);
        const auto t0 = std::chrono::steady_clock::now();
        auto tokens = m_engine.decodeWindow(m_buffer.data() + offset, window, m_nextWindow);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ++m_runs;                       // build 1142
        m_runMsSum += ms;
        m_runMsMax = std::max(m_runMsMax, ms);
        auto out = merge(m_nextWindow, std::move(tokens));
        committed.insert(committed.end(), out.begin(), out.end());
        m_nextWindow += m_hop;
    }
    // Keep only what a future window needs.
    if (m_nextWindow > m_bufferStart) {
        const auto drop = static_cast<std::size_t>(
            std::min<std::int64_t>(m_nextWindow - m_bufferStart, static_cast<std::int64_t>(m_buffer.size())));
        m_buffer.erase(m_buffer.begin(), m_buffer.begin() + static_cast<std::ptrdiff_t>(drop));
        m_bufferStart += static_cast<std::int64_t>(drop);
    }
    return committed;
}

namespace {
using Token = DeepRttyEngine::Token;

// _align(): time-constrained alignment of two short token sequences.
std::vector<std::pair<const Token*, const Token*>> alignTokens(const std::vector<Token>& a,
                                                               const std::vector<Token>& b,
                                                               double tolerance)
{
    const std::size_t n = a.size(), m = b.size();
    constexpr double gap = 1.0;
    std::vector<double> cost((n + 1) * (m + 1), std::numeric_limits<double>::infinity());
    std::vector<signed char> move((n + 1) * (m + 1), 0);   // 0 pair, 1 a-only, 2 b-only
    const auto at = [m](std::size_t i, std::size_t j) { return i * (m + 1) + j; };
    for (std::size_t i = 0; i <= n; ++i) { cost[at(i, 0)] = static_cast<double>(i) * gap; move[at(i, 0)] = 1; }
    for (std::size_t j = 0; j <= m; ++j) { cost[at(0, j)] = static_cast<double>(j) * gap; move[at(0, j)] = 2; }
    for (std::size_t i = 1; i <= n; ++i) {
        for (std::size_t j = 1; j <= m; ++j) {
            double best = cost[at(i - 1, j)] + gap;
            signed char step = 1;
            if (cost[at(i, j - 1)] + gap < best) {
                best = cost[at(i, j - 1)] + gap;
                step = 2;
            }
            const double dt = std::abs(static_cast<double>(a[i - 1].sample - b[j - 1].sample));
            if (dt <= tolerance) {
                const double pair = cost[at(i - 1, j - 1)] + 0.5 * dt / tolerance
                                    + (a[i - 1].code == b[j - 1].code ? 0.0 : 0.9);
                if (pair <= best) {
                    best = pair;
                    step = 0;
                }
            }
            cost[at(i, j)] = best;
            move[at(i, j)] = step;
        }
    }
    std::vector<std::pair<const Token*, const Token*>> pairs;
    std::size_t i = n, j = m;
    while (i || j) {
        const signed char step = move[at(i, j)];
        if (step == 0 && i && j) {
            pairs.emplace_back(&a[i - 1], &b[j - 1]);
            --i;
            --j;
        } else if ((step == 1 && i) || !j) {
            pairs.emplace_back(&a[i - 1], nullptr);
            --i;
        } else {
            pairs.emplace_back(nullptr, &b[j - 1]);
            --j;
        }
    }
    std::reverse(pairs.begin(), pairs.end());
    return pairs;
}
} // namespace

// OverlapMerger.push()
std::vector<Token> DeepRttyStream::merge(std::int64_t windowStart, std::vector<Token> tokens)
{
    const int window = DeepRttyEngine::kWindowSamples;
    const double reliableStart = static_cast<double>(windowStart) + (m_windows ? m_edgeGuard : 0);
    tokens.erase(std::remove_if(tokens.begin(), tokens.end(),
                                [reliableStart](const Token& t) { return t.sample < reliableStart; }),
                 tokens.end());
    ++m_windows;
    if (m_windows == 1) {
        m_pending = std::move(tokens);
        m_pendingReliableEnd = static_cast<double>(windowStart + window - m_edgeGuard);
        return {};
    }

    double zoneStart = m_haveCutoff ? std::max(reliableStart, m_cutoff) : reliableStart;
    double zoneEnd = m_pendingReliableEnd;
    if (zoneEnd < zoneStart) {
        zoneStart = zoneEnd = 0.5 * (zoneStart + zoneEnd);
    }
    const double middle = 0.5 * (zoneStart + zoneEnd);

    std::vector<Token> committed, previous, current;
    for (const Token& t : m_pending) {
        if (t.sample < zoneStart)
            committed.push_back(t);
        else if (t.sample <= zoneEnd)
            previous.push_back(t);
    }
    for (const Token& t : tokens) {
        if (t.sample >= zoneStart && t.sample <= zoneEnd)
            current.push_back(t);
    }
    std::vector<Token> merged;
    for (const auto& [oldT, newT] : alignTokens(previous, current, m_tolerance)) {
        if (oldT && newT)
            merged.push_back(oldT->score >= newT->score ? *oldT : *newT);
        else if (oldT && oldT->sample < middle)
            merged.push_back(*oldT);
        else if (newT && newT->sample >= middle)
            merged.push_back(*newT);
    }
    std::stable_sort(merged.begin(), merged.end(),
                     [](const Token& x, const Token& y) { return x.sample < y.sample; });
    committed.insert(committed.end(), merged.begin(), merged.end());

    m_cutoff = zoneEnd;
    m_haveCutoff = true;
    m_pending.clear();
    for (const Token& t : tokens) {
        if (t.sample > zoneEnd)
            m_pending.push_back(t);
    }
    m_pendingReliableEnd = static_cast<double>(windowStart + window - m_edgeGuard);
    return committed;
}

// ---------------------------------------------------------------------------

std::string DeepRttyIta2::decode(const std::vector<DeepRttyEngine::Token>& tokens)
{
    // ITA2 letters by code; figures per US-TTY (rtty_stream.py's tables).
    static constexpr char kLetters[32] = {
        0,  'E', '\n', 'A', ' ', 'S', 'I', 'U', '\r', 'D', 'R', 'J', 'N', 'F', 'C', 'K',
        'T', 'Z', 'L', 'W', 'H', 'Y', 'P', 'Q', 'O', 'B', 'G', 0,   'M', 'X', 'V', 0 };
    static constexpr char kFigures[32] = {
        0,  '3', '\n', '-', ' ', 0,   '8', '7', '\r', '$', '4', '\'', ',', '!', ':', '(',
        '5', '"', ')', '2', '#', '6', '0', '1', '9', '?', '&', 0,   '.', '/', ';', 0 };
    constexpr int kNul = 0, kFigs = 27, kLtrs = 31, kSpace = 4;
    std::string out;
    for (const auto& t : tokens) {
        const int code = t.code;
        if (code < 0 || code > 31 || code == kNul)
            continue;
        if (code == kLtrs) { m_figures = false; continue; }
        if (code == kFigs) { m_figures = true; continue; }
        const char ch = (m_figures ? kFigures : kLetters)[code];
        if (ch)
            out.push_back(ch);
        if (code == kSpace)
            m_figures = false;   // unshift on space (USOS)
    }
    return out;
}

} // namespace AetherSDR
