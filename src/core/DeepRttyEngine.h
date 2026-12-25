#pragma once

// ANAN fork build 1105 (operator, 18.12: "which decoder do we have? We need
// the best one, DeepRTTY").
//
// Provenance: the spectrogram, the greedy CTC read-out and the overlapping-
// window merge are a C++ port of examples/python/rtty_stream.py from
// e04/DeepRTTY (https://github.com/e04/DeepRTTY, commit 9cc243b7, MIT licence,
// Copyright (c) 2026 e04). The trained weights are not shipped: they are
// downloaded on first use from that commit, size and SHA-256 checked.
//
// Model contract, pinned to that commit's model.onnx.json:
//   input  "spectrogram" float32 [1, 1, T, 25]  (bins 52..76 of a 256-point
//          FFT at 3200 Hz = 650..950 Hz; hop 24, periodic Hann 96 centred)
//   output "log_probs"   float32 [1, T/2, 33]   (32 ITA2 codes + CTC blank 32)
//   audio: 3200 Hz, 45.45 Bd, 170 Hz shift, mark 715 Hz, space 885 Hz.
//   normalisation "noise_q25_active_log1p"; windows of 6 s.
//
// Qt-free apart from the caller's resampler (DeepRttyFrontEnd lives in
// RttyDecoder); ORT calls compile out without HAVE_ONNX.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#ifdef HAVE_ONNX
#include <onnxruntime_cxx_api.h>
#endif

namespace AetherSDR {

class DeepRttyEngine {
public:
    static constexpr int    kSampleRate    = 3200;
    static constexpr int    kFftLength     = 256;
    static constexpr int    kWinLength     = 96;
    static constexpr int    kHopLength     = 24;
    static constexpr int    kOutputHop     = 48;      // hop x output_time_stride 2
    static constexpr int    kStartBin      = 52;      // ceil(650 / 12.5)
    static constexpr int    kFreqBins      = 25;      // floor(950 / 12.5) + 1 - 52
    static constexpr int    kNumClasses    = 33;
    static constexpr int    kBlankIndex    = 32;
    static constexpr int    kWindowSamples = 6 * kSampleRate;   // 6 s
    static constexpr double kMarkHz        = 715.0;
    static constexpr double kSpaceHz       = 885.0;
    static constexpr double kBaud          = 45.45;
    static constexpr int    kShiftHz       = 170;

    struct Token { std::int64_t sample; int code; float score; };

    DeepRttyEngine();
    ~DeepRttyEngine();
    DeepRttyEngine(const DeepRttyEngine&) = delete;
    DeepRttyEngine& operator=(const DeepRttyEngine&) = delete;

    bool loadModel(const std::string& utf8Path);
    bool isLoaded() const { return m_loaded; }

    // One window of 3200 Hz audio (mark 715 / space 885) -> greedy CTC
    // tokens, each stamped with its sample position inside the window
    // (start + run centre x kOutputHop) and its peak posterior.
    std::vector<Token> decodeWindow(const float* audio, int samples, std::int64_t start) const;

    // The model input for a window, row-major [frames x kFreqBins]; exposed for
    // tests against the reference implementation.
    static std::vector<float> spectrogram(const float* audio, int samples, int* frames);

private:
    bool m_loaded{false};
#ifdef HAVE_ONNX
    Ort::Env            m_env;
    Ort::SessionOptions m_sessionOpts;
    std::unique_ptr<Ort::Session> m_session;
    Ort::MemoryInfo     m_memInfo;
#endif
};

// rtty_stream.py's StreamingDecoder + OverlapMerger: 6 s windows every
// ~4 s (on the output-frame grid), tokens within 0.5 s of an interior edge
// ignored, and the overlap of consecutive windows aligned so each character
// is emitted once. Output is final once returned.
class DeepRttyStream {
public:
    // ANAN fork build 1142: hopSeconds, the step between the windows (the
    // reference's 4 s; less: less latency, more runs of the model).
    explicit DeepRttyStream(const DeepRttyEngine& engine, double hopSeconds = 4.0);
    // The model's runs since the last call: their number, mean and longest
    // time (ms).
    void takeTiming(int& runs, double& meanMs, double& maxMs);

    // Append 3200 Hz audio; returns the tokens that became final.
    std::vector<DeepRttyEngine::Token> push(const float* audio, int samples);
    void reset();

private:
    std::vector<DeepRttyEngine::Token> merge(std::int64_t windowStart,
                                             std::vector<DeepRttyEngine::Token> tokens);

    const DeepRttyEngine& m_engine;
    int m_hop;
    int m_edgeGuard;
    double m_tolerance;

    std::vector<float> m_buffer;       // samples from m_bufferStart on
    std::int64_t m_bufferStart{0};
    std::int64_t m_nextWindow{0};

    std::vector<DeepRttyEngine::Token> m_pending;
    double m_pendingReliableEnd{0.0};
    double m_cutoff{0.0};
    bool m_haveCutoff{false};
    int m_windows{0};
    int m_runs{0};                     // build 1142: takeTiming()
    double m_runMsSum{0.0}, m_runMsMax{0.0};
};

// ITA2 (US-TTY figures) with LTRS/FIGS kept across calls and unshift on space.
class DeepRttyIta2 {
public:
    std::string decode(const std::vector<DeepRttyEngine::Token>& tokens);
    void reset() { m_figures = false; }
private:
    bool m_figures{false};
};

} // namespace AetherSDR
