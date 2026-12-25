#include "RttyTx.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace AetherSDR {

namespace {
constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;
constexpr int kLtrs = 0x1F;
constexpr int kFigs = 0x1B;
constexpr int kSpace = 0x04;
constexpr int kCr = 0x08;
constexpr int kLf = 0x02;
constexpr double kAmplitude = 0.9;
constexpr double kRiseSeconds = 0.005;
constexpr double kTransitionBits = 0.25;

// ITA2 / US-TTY, the receive decoder's tables (RttyDecoder.cpp) read the
// other way: code (bit 0 sent first) -> character.
constexpr char kLtrsTable[32] = {
    '\0', 'E', '\n', 'A', ' ', 'S', 'I', 'U',
    '\r', 'D',  'R', 'J', 'N', 'F', 'C', 'K',
     'T', 'Z',  'L', 'W', 'H', 'Y', 'P', 'Q',
     'O', 'B',  'G', '\0', 'M', 'X', 'V', '\0'
};
constexpr char kFigsTable[32] = {
    '\0', '3', '\n', '-', ' ', '\a', '8', '7',
    '\r', '$',  '4','\'', ',', '!', ':', '(',
     '5', '"',  ')', '2', '#', '6', '0', '1',
     '9', '?',  '&', '\0', '.', '/', ';', '\0'
};
} // namespace

RttyTx& RttyTx::instance()
{
    static RttyTx tx;
    return tx;
}

void RttyTx::setParams(double baud, int shiftHz, bool reverse)
{
    if (baud >= 10.0 && baud <= 300.0)
        m_baud.store(baud, std::memory_order_relaxed);
    if (shiftHz >= 20 && shiftHz <= 1000)
        m_shift.store(shiftHz, std::memory_order_relaxed);
    m_reverse.store(reverse, std::memory_order_relaxed);
}

int RttyTx::ltrsCode(char c)
{
    for (int i = 0; i < 32; ++i)
        if (kLtrsTable[i] == c && c != '\0')
            return i;
    return -1;
}

int RttyTx::figsCode(char c)
{
    for (int i = 0; i < 32; ++i)
        if (kFigsTable[i] == c && c != '\0' && c != '\a')
            return i;
    return -1;
}

bool RttyTx::sendable(char c)
{
    if (c == '\n' || c == ' ')
        return true;
    if (c == '\r' || c == '\a' || c == '\0')
        return false;
    const char u = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return ltrsCode(u) >= 0 || figsCode(u) >= 0;
}

int RttyTx::push(const std::string& text)
{
    int n = 0;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (char c : text) {
        if (c == kRxMark) {
            m_queue.push_back(c);
            continue;
        }
        if (!sendable(c))
            continue;
        m_queue.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        ++n;
    }
    return n;
}

bool RttyTx::popBack()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_queue.empty() || m_queue.back() == kRxMark)
        return false;
    m_queue.pop_back();
    return true;
}

int RttyTx::clearPending()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const int n = static_cast<int>(std::count_if(m_queue.begin(), m_queue.end(),
                                                 [](char c) { return c != kRxMark; }));
    m_queue.clear();
    return n;
}

bool RttyTx::pending() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return !m_queue.empty();
}

int RttyTx::nextCode()
{
    if (!m_pendingCodes.empty()) {
        const int code = m_pendingCodes.front();
        m_pendingCodes.erase(m_pendingCodes.begin());
        return code;
    }
    if (m_holdMark) {
        // Build 1137: resume() -- text queued after the RX point goes out
        // in this over.
        if (!m_resume.exchange(false, std::memory_order_acq_rel))
            return -1;
        m_holdMark = false;
        m_holding.store(false, std::memory_order_release);
    }
    if (m_leadIn > 0) {
        --m_leadIn;
        m_figs = false;
        return kLtrs;
    }
    char c = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_queue.empty()) {
            m_figs = false;
            return kLtrs;   // diddle
        }
        c = m_queue.front();
        m_queue.pop_front();
    }
    if (c == kRxMark) {
        m_resume.store(false, std::memory_order_release);
        m_holding.store(true, std::memory_order_release);
        m_holdMark = true;
        m_rxReached.store(true, std::memory_order_release);
        return -1;
    }
    m_sent.fetch_add(1, std::memory_order_acq_rel);
    if (c == '\n') {
        m_pendingCodes.push_back(kLf);
        return kCr;
    }
    if (c == ' ') {
        m_figs = false;   // TX UOS: the receivers unshift on the space
        return kSpace;
    }
    const int l = ltrsCode(c);
    if (l >= 0) {
        if (m_figs) {
            m_figs = false;
            m_pendingCodes.push_back(l);
            return kLtrs;
        }
        return l;
    }
    const int f = figsCode(c);
    if (f >= 0) {
        if (!m_figs) {
            m_figs = true;
            m_pendingCodes.push_back(f);
            return kFigs;
        }
        return f;
    }
    return kLtrs;   // not reached: push() keeps only sendable characters
}

void RttyTx::startCode(int code)
{
    m_bits[0] = 0;                               // start: space
    for (int b = 0; b < 5; ++b)
        m_bits[1 + b] = (code >> b) & 1;         // LSB first, 1 = mark
    m_bits[6] = 1;                               // stop: mark, 1.5 bits
    m_bitIndex = 0;
    m_inFrame = true;
}

void RttyTx::fill(float* out, unsigned long n, bool keyed)
{
    if (!out || n == 0)
        return;
    if (!keyed || m_tuneHold.load(std::memory_order_acquire)) {
        m_running = false;
        m_inFrame = false;
        m_holdMark = false;
        m_holding.store(false, std::memory_order_release);
        m_resume.store(false, std::memory_order_release);
        m_pendingCodes.clear();
        m_ramp = 0.0;
        std::fill(out, out + n, 0.0f);
        return;
    }
    const double markHz = static_cast<double>(kMarkAudioHz);
    const int shift = m_shift.load(std::memory_order_relaxed);
    const double spaceHz = m_reverse.load(std::memory_order_relaxed) ? markHz + shift : markHz - shift;
    if (!m_running) {
        m_running = true;
        m_leadIn = 2;
        m_figs = false;
        m_holdMark = false;
        m_holding.store(false, std::memory_order_release);
        m_resume.store(false, std::memory_order_release);
        m_pendingCodes.clear();
        m_phase = 0.0;
        m_bitPos = 0.0;
        m_ramp = 0.0;
        m_freqFrom = m_freqTo = markHz;
        m_trPos = m_trLen = 0.0;
        m_inFrame = false;
    }
    const double rampStep = 1.0 / (kRiseSeconds * kRate);
    for (unsigned long k = 0; k < n; ++k) {
        if (!m_inFrame) {
            const int code = nextCode();
            if (code >= 0) {
                m_bitLen = kRate / m_baud.load(std::memory_order_relaxed);
                startCode(code);
                const double target = m_bits[0] ? markHz : spaceHz;
                if (target != m_freqTo) {
                    m_freqFrom = m_freqTo;
                    m_freqTo = target;
                    m_trPos = 0.0;
                    m_trLen = kTransitionBits * m_bitLen;
                }
            } else if (m_freqTo != markHz) {   // hold mark
                m_freqFrom = m_freqTo;
                m_freqTo = markHz;
                m_trPos = 0.0;
                m_trLen = kTransitionBits * kRate / m_baud.load(std::memory_order_relaxed);
            }
        }
        double f = m_freqTo;
        if (m_trPos < m_trLen) {
            f = m_freqFrom + (m_freqTo - m_freqFrom) * 0.5 * (1.0 - std::cos(kPi * m_trPos / m_trLen));
            m_trPos += 1.0;
        }
        m_phase += 2.0 * kPi * f / kRate;
        if (m_phase > 2.0 * kPi)
            m_phase -= 2.0 * kPi;
        if (m_ramp < 1.0)
            m_ramp = std::min(1.0, m_ramp + rampStep);
        out[k] = static_cast<float>(kAmplitude * m_ramp * std::sin(m_phase));

        if (!m_inFrame)
            continue;
        m_bitPos += 1.0;
        const double len = (m_bitIndex == 6) ? 1.5 * m_bitLen : m_bitLen;
        if (m_bitPos >= len) {
            m_bitPos -= len;
            ++m_bitIndex;
            if (m_bitIndex > 6) {
                m_inFrame = false;   // the next sample starts the next frame
                continue;
            }
            const double target = m_bits[m_bitIndex] ? markHz : spaceHz;
            if (target != m_freqTo) {
                m_freqFrom = m_freqTo;
                m_freqTo = target;
                m_trPos = 0.0;
                m_trLen = kTransitionBits * m_bitLen;
            }
        }
    }
}

} // namespace AetherSDR
