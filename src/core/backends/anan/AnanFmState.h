#pragma once

// ANAN fork build 1230 (operator, 31.12: "a new FM applet: CTCSS codes for the
// receiver's squelch and for the transmitter, the repeater offset for the
// transmitter -- standard ones and your own, plus or minus -- for work through
// a transverter, with the transmit frequency checked against the band").
//
// The FM applet's options live in AppSettings (the keys below); the GUI
// writes them, Hl2Backend::ananPushFm() reads them on its 300 ms tick and on
// the applet's "anan.fm" call, and pushes them at every receiver's WDSP chain
// (Hl2RxDsp::setFmTone) and the modulator (Hl2TxDsp::setFmOptions). What the
// backend knows and the applet shows -- the tone detector's reading, the
// transmit frequency with the offset, a refusal -- comes back through
// AnanFmState.

#include "core/AppSettings.h"

#include <QMutex>
#include <QMutexLocker>
#include <QString>

#include <algorithm>
#include <atomic>
#include <cmath>

namespace AetherSDR::anan {

namespace fmkeys {
inline constexpr const char* kRxToneSql   = "AnanFmRxToneSql";    // True / False
inline constexpr const char* kRxToneHz    = "AnanFmRxToneHz";     // Hz
inline constexpr const char* kRxNotch     = "AnanFmRxNotch";      // True / False (default True)
inline constexpr const char* kTxCtcss     = "AnanFmTxCtcss";      // True / False
inline constexpr const char* kTxToneHz    = "AnanFmTxToneHz";     // Hz
inline constexpr const char* kTxSameAsRx  = "AnanFmTxSameAsRx";   // True / False (default True)
inline constexpr const char* kTxTonePct   = "AnanFmTxTonePct";    // % of the deviation
inline constexpr const char* kDeviation   = "AnanFmDeviationHz";  // 5000 / 2500
inline constexpr const char* kRptDir      = "AnanFmRptDir";       // -1 / 0 / +1
inline constexpr const char* kRptOffsetHz = "AnanFmRptOffsetHz";  // Hz
// Build 1236: six repeater profiles per band (10 m, 6 m and up), in place of
// builds 1230-1235's single per-band offset memory.
inline constexpr const char* kProfPrefix   = "AnanFmProf_";        // + band + "_" + 1..6: JSON
inline constexpr const char* kProfActive   = "AnanFmProfActive_";  // + band: the profile in use, -1 none
inline constexpr const char* kTone1750Pct = "AnanFmTone1750Pct";  // % of full scale
inline constexpr const char* kTone1750Ms  = "AnanFmTone1750Ms";   // burst length
inline constexpr const char* kBeep        = "AnanFmBeep";         // True / False: beep at key-down (build 1235)
// Build 1234: View > Appearance > Title Bar > FM Applet. Off: the FM button
// goes and the backend runs FM as without the applet (no tone squelch, no
// CTCSS, simplex, 5 kHz).
inline constexpr const char* kAppletEnabled = "FmAppletEnabled";  // True / False (default True)
} // namespace fmkeys

struct FmOptions {
    bool rxToneSql = false;
    double rxToneHz = 88.5;
    bool rxNotch = true;
    bool txCtcss = false;
    double txToneHz = 88.5;
    double txTonePct = 10.0;
    double deviationHz = 5000.0;
    int rptDir = 0;
    double rptOffsetHz = 600'000.0;
    double tone1750Pct = 30.0;

    static FmOptions load()
    {
        auto& st = AppSettings::instance();
        auto flag = [&st](const char* key, bool def) {
            return st.value(QLatin1String(key), def ? QStringLiteral("True") : QStringLiteral("False"))
                       .toString() == QLatin1String("True");
        };
        auto num = [&st](const char* key, double def, double lo, double hi) {
            const double v = st.value(QLatin1String(key), def).toDouble();
            return std::isfinite(v) ? std::clamp(v, lo, hi) : def;
        };
        FmOptions o;
        if (!flag(fmkeys::kAppletEnabled, true))
            return o;   // build 1234: the applet is off -- every option at rest
        o.rxToneSql = flag(fmkeys::kRxToneSql, false);
        o.rxToneHz = num(fmkeys::kRxToneHz, 88.5, 60.0, 260.0);
        o.rxNotch = flag(fmkeys::kRxNotch, true);
        o.txCtcss = flag(fmkeys::kTxCtcss, false);
        o.txToneHz = flag(fmkeys::kTxSameAsRx, true) ? o.rxToneHz
                                                      : num(fmkeys::kTxToneHz, 88.5, 60.0, 260.0);
        o.txTonePct = num(fmkeys::kTxTonePct, 10.0, 2.0, 30.0);
        o.deviationHz = num(fmkeys::kDeviation, 5000.0, 1000.0, 10000.0);
        o.rptDir = std::clamp(st.value(QLatin1String(fmkeys::kRptDir), 0).toInt(), -1, 1);
        o.rptOffsetHz = num(fmkeys::kRptOffsetHz, 600'000.0, 0.0, 100'000'000.0);
        o.tone1750Pct = num(fmkeys::kTone1750Pct, 30.0, 5.0, 90.0);
        return o;
    }
    // The offset the transmitter takes in FM, Hz (0: simplex).
    [[nodiscard]] double offsetHz() const noexcept { return rptDir * rptOffsetHz; }
};

// Written by the backend, read by the FM applet.
class AnanFmState {
public:
    static AnanFmState& instance()
    {
        static AnanFmState s;
        return s;
    }
    // The tone detector of the transmitting receiver (Hl2RxDsp::fmToneReading).
    std::atomic<bool> toneValid{false};
    std::atomic<bool> toneOpen{false};
    std::atomic<double> toneFrac{0.0};
    std::atomic<double> toneLevel{0.0};
    std::atomic<double> heardHz{0.0};
    // The transmitter: its dial (the receiver), where it would transmit, and
    // the offset in force (0 outside FM, on SPLIT, or simplex).
    std::atomic<double> dialHz{0.0};
    std::atomic<double> txHz{0.0};
    std::atomic<double> offsetHz{0.0};
    std::atomic<bool> fmMode{false};
    std::atomic<bool> connected{false};
    // The 1750 Hz call tone is going out (the applet's burst).
    std::atomic<bool> tone1750{false};
    // The applet's Scan button: the detector looks for the standard tones.
    std::atomic<bool> scanWanted{false};

    void setRefusal(const QString& text)
    {
        QMutexLocker lock(&m_mutex);
        m_refusal = text;
    }
    [[nodiscard]] QString refusal() const
    {
        QMutexLocker lock(&m_mutex);
        return m_refusal;
    }

private:
    mutable QMutex m_mutex;
    QString m_refusal;   // empty: transmit allowed at txHz
};

} // namespace AetherSDR::anan
