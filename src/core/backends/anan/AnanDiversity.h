#pragma once

// ANAN fork build 1184 (operator, 28.12: "diversity, manual and automatic, for
// radios with two ADCs, as an applet: the docked one only the most important
// buttons and controls, the expanded one the full settings, controls, graphs,
// information; the automatic one ideally works with the applet folded").
//
// What the Div applet (UI thread), the radio's transport (its own thread, where
// the I/Q of both ADCs arrives) and Hl2Backend (the I/O thread, which knows the
// first receiver's filter and shift) share. Plain data under one mutex; the
// transport sees a change by the generation number it last applied.
//
// Build 1201: over Protocol 1 as well (ANGELIA / ORION / ORION MkII, five
// DDCs): DDC0 on RX1's ADC, DDC1 -- its diversity partner, on RX1's
// frequency -- on the other; not synchronised by a command there, so a retune
// may move their relative phase (the estimator follows).
//
// The engine (P2Transport, Protocol 2 boards with two ADCs and DDC0 / DDC1
// free for it -- ANAN-100D / 200D / 7000 / 8000 / G2): DDC0 on ADC1 and DDC1 on
// ADC2, both on RX1's frequency and rate, DDC1 synchronised to DDC0 (the pair
// PureSignal uses while it transmits); the two streams go through WDSP 2.2.0's
// Diversity Mixer (div.c) and its Adaptive Null Estimator (anull.c, WDSP Guide
// rev 2.2.0 section 8.7), and the mix is RX1's I/Q -- its audio and its
// panadapter. Stream 0 is the reference ADC, stream 1 the auxiliary one, whose
// gain and phase the manual controls set; the estimator, when on, sets them
// itself (floor mode: broadband local noise, nothing to press; passband mode:
// interference in the passband, shown to it by Acquire between overs).

#include "core/AppSettings.h"

#include <QDateTime>
#include <QString>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>

namespace AetherSDR::anan {

struct AnanDivSettings {
    bool enabled = false;        // the mixer feeds RX1
    int output = 2;              // 0: the reference ADC alone, 1: the auxiliary ADC alone, 2: the mix
    int refAdc = 0;              // the reference: 0 = ADC1 (RX1's antennas), 1 = ADC2
    double gainDb = 0.0;         // the auxiliary stream's manual gain, -40 .. +20 dB
    double phaseDeg = 180.0;     // and phase, -180 .. 180 degrees
    bool autoOn = true;          // the estimator sets them (else the manual ones)
    int mode = 0;                // estimator: 0 floor (wideband), 1 passband (Acquire),
                                 // 2 passband with NNR ("Passband Auto", build 1205)
    bool hold = false;           // the estimator's multiplier held
    bool combine = false;        // combining against fading (WDSP 8.7.9)
    double tau = 0.2;            // estimator time-constant, s
    double threshold = 0.25;     // coherence below which nothing is applied
    double guard = 1500.0;       // Hz beyond the passband not used (floor mode)
    double halfWidth = 60000.0;  // Hz from the passband's centre to the estimation band's edge
    unsigned acquireCount = 0;   // incremented by Acquire
    unsigned restartCount = 0;   // incremented by Restart (flush)
};

struct AnanDivStatus {
    bool available = false;      // the radio can (two ADCs, DDC0 / DDC1 free; Protocol 1 since 1201)
    QString reason;              // why not, when not available
    bool feeding = false;        // RX1 runs from the mix now
    int rateHz = 0;
    // GetEXTANULLInfo (16), GetEXTANULLCombineInfo (8), GetEXTANULLSearchInfo (8)
    std::array<double, 16> info{};
    std::array<double, 8> combine{};
    std::array<double, 8> search{};
    double weightI = 0.0, weightQ = 0.0;   // the auxiliary stream's multiplier in force
    double refLevelDb = -200.0, auxLevelDb = -200.0, outLevelDb = -200.0;   // stream powers, dBFS
    // Build 1205: the estimator's mode in force -- Passband Auto (2) falls
    // back to Wideband (0) in the data modes (WDSP Guide 8.7.3); -1 unknown.
    int modeInForce = -1;
    qint64 updatedMs = 0;
    unsigned seq = 0;            // incremented at each publish
};

class AnanDiversity {
public:
    static AnanDiversity& instance()
    {
        static AnanDiversity d;
        return d;
    }

    AnanDivSettings settings() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_settings;
    }
    // Without the lock (the transport, at each packet).
    unsigned generation() const { return m_genAtomic.load(std::memory_order_acquire); }
    // Settings and their generation together (the transport).
    AnanDivSettings settings(unsigned& gen) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        gen = m_gen;
        return m_settings;
    }
    void setSettings(const AnanDivSettings& s)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_settings = clamped(s);
            m_genAtomic.store(++m_gen, std::memory_order_release);
        }
    }
    // The settings to AppSettings (the applet, a moment after a change).
    void persist() const { save(settings()); }

    // RX1's passband in the streams (f_low + shift .. f_high + shift) and its
    // shift, from Hl2Backend; a change is a new generation. Build 1205: and
    // what kind of mode RX1 is in -- kModeVoice, kModeCw, kModeData (the
    // NNR model of Passband Auto, or Wideband in its place).
    static constexpr int kModeVoice = 0;
    static constexpr int kModeCw = 1;
    static constexpr int kModeData = 2;
    void setPassband(double lowHz, double highHz, double shiftHz, int modeKind)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (lowHz == m_pbLow && highHz == m_pbHigh && shiftHz == m_pbShift && modeKind == m_pbKind)
            return;
        m_pbLow = lowHz;
        m_pbHigh = highHz;
        m_pbShift = shiftHz;
        m_pbKind = modeKind;
        m_pbValid = true;
        m_genAtomic.store(++m_gen, std::memory_order_release);
    }
    bool passband(double& lowHz, double& highHz, double& shiftHz, int& modeKind) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        lowHz = m_pbLow;
        highHz = m_pbHigh;
        shiftHz = m_pbShift;
        modeKind = m_pbKind;
        return m_pbValid;
    }

    void publish(AnanDivStatus st)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        st.updatedMs = QDateTime::currentMSecsSinceEpoch();
        st.seq = m_status.seq + 1;
        m_status = st;
    }
    AnanDivStatus status() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_status;
    }

private:
    AnanDiversity()
    {
        auto& st = AppSettings::instance();
        const auto b = [&st](const char* k, bool def) {
            return st.value(QString::fromLatin1(k), def ? QStringLiteral("True") : QStringLiteral("False"))
                       .toString() == QLatin1String("True");
        };
        const auto d = [&st](const char* k, double def) {
            return st.value(QString::fromLatin1(k), def).toDouble();
        };
        AnanDivSettings s;
        // Off at every start: the mix replaces RX1's own I/Q, which the
        // operator must ask for in this session.
        s.enabled = false;
        s.output = st.value(QStringLiteral("AnanDivOutput"), 2).toInt();
        s.refAdc = st.value(QStringLiteral("AnanDivRefAdc"), 0).toInt();
        s.gainDb = d("AnanDivGainDb", 0.0);
        s.phaseDeg = d("AnanDivPhaseDeg", 180.0);
        s.autoOn = b("AnanDivAuto", true);
        s.mode = st.value(QStringLiteral("AnanDivMode"), 0).toInt();
        s.hold = false;
        s.combine = b("AnanDivCombine", false);
        s.tau = d("AnanDivTau", 0.2);
        s.threshold = d("AnanDivThreshold", 0.25);
        s.guard = d("AnanDivGuard", 1500.0);
        s.halfWidth = d("AnanDivHalfWidth", 60000.0);
        m_settings = clamped(s);
    }

    static AnanDivSettings clamped(AnanDivSettings s)
    {
        s.output = std::clamp(s.output, 0, 2);
        s.refAdc = std::clamp(s.refAdc, 0, 1);
        s.gainDb = std::isfinite(s.gainDb) ? std::clamp(s.gainDb, -40.0, 20.0) : 0.0;
        if (!std::isfinite(s.phaseDeg))
            s.phaseDeg = 180.0;
        while (s.phaseDeg > 180.0)
            s.phaseDeg -= 360.0;
        while (s.phaseDeg < -180.0)
            s.phaseDeg += 360.0;
        s.mode = std::clamp(s.mode, 0, 2);
        s.tau = std::isfinite(s.tau) ? std::clamp(s.tau, 0.064, 5.0) : 0.2;
        s.threshold = std::isfinite(s.threshold) ? std::clamp(s.threshold, 0.0, 1.0) : 0.25;
        s.guard = std::isfinite(s.guard) ? std::clamp(s.guard, 0.0, 20000.0) : 1500.0;
        s.halfWidth = std::isfinite(s.halfWidth) ? std::clamp(s.halfWidth, 2000.0, 400000.0) : 60000.0;
        return s;
    }

public:
    static void save(const AnanDivSettings& s)
    {
        auto& st = AppSettings::instance();
        const auto tf = [](bool v) { return v ? QStringLiteral("True") : QStringLiteral("False"); };
        st.setValue(QStringLiteral("AnanDivOutput"), s.output);
        st.setValue(QStringLiteral("AnanDivRefAdc"), s.refAdc);
        st.setValue(QStringLiteral("AnanDivGainDb"), s.gainDb);
        st.setValue(QStringLiteral("AnanDivPhaseDeg"), s.phaseDeg);
        st.setValue(QStringLiteral("AnanDivAuto"), tf(s.autoOn));
        st.setValue(QStringLiteral("AnanDivMode"), s.mode);
        st.setValue(QStringLiteral("AnanDivCombine"), tf(s.combine));
        st.setValue(QStringLiteral("AnanDivTau"), s.tau);
        st.setValue(QStringLiteral("AnanDivThreshold"), s.threshold);
        st.setValue(QStringLiteral("AnanDivGuard"), s.guard);
        st.setValue(QStringLiteral("AnanDivHalfWidth"), s.halfWidth);
        st.save();
    }

private:
    mutable std::mutex m_mutex;
    AnanDivSettings m_settings;
    unsigned m_gen = 1;
    std::atomic<unsigned> m_genAtomic{1};
    double m_pbLow = 150.0, m_pbHigh = 2850.0, m_pbShift = 0.0;
    int m_pbKind = kModeVoice;
    bool m_pbValid = false;
    AnanDivStatus m_status;
};

} // namespace AetherSDR::anan
