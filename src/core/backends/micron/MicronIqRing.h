#pragma once

// MicronSDR branch, element 1 (operator, 30.11: "the USB work is more time
// critical, so the thread layout and the buffer sizes must be exactly as in
// MicronSDR"). A copy of MicronSDR's IqRing (SdrPlugin/MicronTrx/IqRing.h):
// a lock-free ring of I/Q float pairs, one writer thread (the USB reader) and
// one reader thread. The size must be a power of two.

#include <atomic>
#include <vector>

namespace AetherSDR::micron {

class MicronIqRing {
public:
    explicit MicronIqRing(unsigned sizePow2 = 65536)
        : m_bufI(sizePow2), m_bufQ(sizePow2), m_size(sizePow2), m_mask(sizePow2 - 1) {}

    // Only while neither thread uses the ring.
    void reset() { m_wr.store(0); m_rd.store(0); }

    unsigned capacity() const { return m_size; }

    // ---- writer side ----
    unsigned freeSpace() const
    {
        return m_size - (m_wr.load(std::memory_order_relaxed) - m_rd.load(std::memory_order_acquire));
    }
    void push(float i, float q)   // the caller checks freeSpace() first
    {
        const unsigned w = m_wr.load(std::memory_order_relaxed);
        m_bufI[w & m_mask] = i;
        m_bufQ[w & m_mask] = q;
        m_wr.store(w + 1, std::memory_order_release);
    }

    // ---- reader side ----
    unsigned available() const
    {
        return m_wr.load(std::memory_order_acquire) - m_rd.load(std::memory_order_relaxed);
    }
    void pop(float* pI, float* pQ, unsigned n)   // n <= available()
    {
        unsigned r = m_rd.load(std::memory_order_relaxed);
        for (unsigned k = 0; k < n; ++k, ++r) {
            pI[k] = m_bufI[r & m_mask];
            pQ[k] = m_bufQ[r & m_mask];
        }
        m_rd.store(r, std::memory_order_release);
    }
    void skip(unsigned n)                        // n <= available()
    {
        m_rd.store(m_rd.load(std::memory_order_relaxed) + n, std::memory_order_release);
    }

private:
    std::vector<float> m_bufI, m_bufQ;
    unsigned m_size, m_mask;
    std::atomic<unsigned> m_wr{0}, m_rd{0};
};

} // namespace AetherSDR::micron
