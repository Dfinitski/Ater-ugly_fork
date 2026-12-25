#pragma once

// ANAN fork build 1109 (operator, 18.12: "RTTY transmit, after MMTTY; the
// macros as the CW ones"): the RTTY transmitter's waveform.
//
// The GUI queues text (and "back to receive here" marks); the transmit thread
// (AnanTxEngine::onMicPacket, the radio's own clock) takes the waveform from
// fill() instead of any microphone while the transmitting receiver is in the
// RTTY mode (armed). As MMTTY sends it:
//   - ITA2 / US-TTY, 1 start bit, 5 data bits (LSB first), 1.5 stop bits;
//   - LTRS / FIGS only where the shift changes, and after a space the shift is
//     taken as LTRS again (TX "UOS": receivers unshift on space);
//   - a new over starts with two LTRS; while the buffer is empty LTRS are sent
//     ("diddle"); after a back-to-receive mark only mark is sent (the GUI
//     unkeys);
//   - continuous phase, the frequency moving between mark and space along a
//     raised cosine (a quarter of a bit), a 5 ms rise at each key.
// Audio frequencies: the mark at kMarkAudioHz, the space `shift` below it
// (above with reverse). The backend puts the carrier kMarkAudioHz below the
// receiver's frequency in this mode, so the mark goes out on the receiver's
// frequency (the RTTY receive convention of build 1104).
//
// No Qt: the transmit thread includes this alone.

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace AetherSDR {

class RttyTx {
public:
    static RttyTx& instance();

    static constexpr int kMarkAudioHz = 2125;
    static constexpr char kRxMark = '\x01';   // "back to receive here" in the queue

    // ---- GUI thread ----
    void setParams(double baud, int shiftHz, bool reverse);
    double baud() const { return m_baud.load(std::memory_order_relaxed); }
    int shiftHz() const { return m_shift.load(std::memory_order_relaxed); }
    bool reverse() const { return m_reverse.load(std::memory_order_relaxed); }

    // Whether ITA2 can send this character (after upper-casing); '\n' can.
    static bool sendable(char c);
    // Queue text: upper-cased, unsendable characters dropped, kRxMark kept.
    // Returns the characters queued (kRxMark not counted).
    int push(const std::string& text);
    // Take back the last character not yet sent (not a kRxMark). False when
    // there is none (it has gone out already).
    bool popBack();
    // Drop everything not yet sent; returns how many characters were dropped.
    int clearPending();
    // Characters taken for sending since the program started (kRxMark not
    // counted); the GUI colours its text with it.
    std::uint64_t sentCount() const { return m_sent.load(std::memory_order_acquire); }
    // A kRxMark has been reached (and the character before it sent). Cleared
    // by the call.
    bool takeRxReached() { return m_rxReached.exchange(false, std::memory_order_acq_rel); }
    bool pending() const;
    // Build 1137: the generator holds mark after a kRxMark until the unkey;
    // text queued since then goes out in this over instead (nothing when it
    // is not holding).
    void resume()
    {
        if (m_holding.load(std::memory_order_acquire))
            m_resume.store(true, std::memory_order_release);
    }
    bool holding() const { return m_holding.load(std::memory_order_acquire); }

    // ---- backend (any thread) ----
    // The transmitting receiver is in the RTTY mode: the transmit thread takes
    // this waveform instead of the microphone.
    void setArmed(bool on) { m_armed.store(on, std::memory_order_release); }
    bool armed() const { return m_armed.load(std::memory_order_acquire); }
    // TUNE is on: its carrier, not the keyer's text (the queue waits).
    void setTuneHold(bool on) { m_tuneHold.store(on, std::memory_order_release); }

    // ---- transmit thread ----
    // `keyed`: the transmitter is on. Unkeyed the generator is reset (the next
    // over starts afresh); the queue is kept.
    void fill(float* mono48k, unsigned long n, bool keyed);

private:
    RttyTx() = default;
    // The next 5-bit code to send (shift codes included), or -1 for "nothing:
    // diddle / mark". Called at a character boundary on the transmit thread.
    int nextCode();
    void startCode(int code);

    static int ltrsCode(char c);
    static int figsCode(char c);

    mutable std::mutex m_mutex;          // m_queue
    std::deque<char> m_queue;
    std::atomic<std::uint64_t> m_sent{0};
    std::atomic<bool> m_rxReached{false};
    std::atomic<bool> m_armed{false};
    std::atomic<bool> m_tuneHold{false};
    std::atomic<bool> m_holding{false};  // build 1137: m_holdMark, seen from the GUI
    std::atomic<bool> m_resume{false};   // build 1137: resume() asked
    std::atomic<double> m_baud{45.45};
    std::atomic<int> m_shift{170};
    std::atomic<bool> m_reverse{false};

    // Transmit-thread state.
    bool m_running = false;              // keyed and started
    int m_leadIn = 0;                    // LTRS still to send at the start
    bool m_figs = false;                 // the receiver's shift as we left it
    bool m_holdMark = false;             // a kRxMark reached: mark only
    std::vector<int> m_pendingCodes;     // codes of the character in hand (shift + char)
    int m_bits[8] = {};                  // the frame: start, 5 data, stop
    int m_bitIndex = 0;                  // 0..6 (6 = stop, 1.5 bits long)
    double m_bitPos = 0.0;               // samples into the current bit
    double m_bitLen = 0.0;               // samples per bit
    bool m_inFrame = false;
    double m_phase = 0.0;
    double m_freqFrom = 0.0, m_freqTo = 0.0;   // the transition in progress
    double m_trPos = 0.0, m_trLen = 0.0;
    double m_ramp = 0.0;                 // 0..1 rise at the key
};

} // namespace AetherSDR
