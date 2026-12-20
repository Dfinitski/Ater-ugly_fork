#pragma once

// ANAN-100D port: per-receiver attenuator state shared between Hl2Backend
// (ANAN mode) and the panadapter ANT panels. Everything here is touched on the
// GUI thread only (the backend's timers and the panels both live there), so it
// is a plain singleton with no locking and no signals: each side polls.
//
// Rule (operator, 28.10.2026): a receiver controls the step attenuator of the
// ADC it listens to. When both receivers use the same ADC, receiver 1 owns it
// and receiver 2's ATT / AUTO / Floor are read-only.

#include "core/AppSettings.h"

#include <QHash>
#include <array>
#include <atomic>
#include <functional>
#include <algorithm>
#include <limits>
#include <QString>

namespace AetherSDR::anan {

// ANAN-100D port (operator, 31.10): the outer 10 % of the DDC span on each
// side is the DDC filter's roll-off. The spectrum is cut to the inner 80 %
// first thing after the FFT, so those dips are neither shown nor seen by the
// AUTO attenuator; the widest view (zoom x1.0) is this fraction of the rate.
// Build 501 (operator, 18.11: "users complain that too much is cut off; cut
// less, as long as the dips do not show"): 5 % a side, the inner 90 %. The
// roll-off itself has not been measured per firmware -- the backend logs the
// edge profile of receiver 1 ("ANAN pan edge profile") for that.
inline constexpr double kUsableSpanFraction = 0.9;
// MicronSDR branch, build 989 (MicronSDR Panarama: WF_STRIP, "a strip of
// synthetic noise, repeated to fill the screen after a zoom-out"): the left
// part of every Micron waterfall row, this fraction of its points, is
// synthetic noise (Hl2Backend::micronPublishView); the panadapter fills the
// waterfall where no row reaches with pixels picked from it at random
// (SpectrumWidget remapHistoryRowInto / texturedquad_rowframes.frag).
inline constexpr double kMicronWfNoiseStripFrac = 0.05;

class AnanUiState {
public:
    static AnanUiState& instance()
    {
        static AnanUiState s;
        return s;
    }
    AnanUiState()
    {
        for (int rx = 0; rx < 2; ++rx)
            autoWanted[rx] = AppSettings::instance()
                                 .value(autoKey(rx), QStringLiteral("False"))
                                 .toString() == QLatin1String("True");
        auto& st = AppSettings::instance();
        sMeterCorrDb = std::clamp(st.value(QStringLiteral("AnanSMeterCorrDb"), 0.0).toDouble(), -50.0, 50.0);
        sMeterUseAtt = st.value(QStringLiteral("AnanSMeterUseAtt"), QStringLiteral("False")).toString()
                       == QLatin1String("True");
        sMeterUseLna = st.value(QStringLiteral("AnanSMeterUseLna"), QStringLiteral("False")).toString()
                       == QLatin1String("True");
        sMeterLnaGainDb = std::clamp(st.value(QStringLiteral("AnanSMeterLnaGainDb"), 0).toInt(), 0, 99);
        // Build 563 (operator, 21.11: "make averaging the default in the
        // settings"): Average unless Peak was chosen. (The fork's display
        // defaults had already written Average once for everybody.)
        sMeterPeak = st.value(QStringLiteral("AnanSMeterDetector"), QStringLiteral("Average")).toString()
                     == QLatin1String("Peak");
        showNoiseLine = st.value(QStringLiteral("AnanShowNoiseLine"), QStringLiteral("True")).toString()
                        == QLatin1String("True");
        // Build 379: waterfall averaging (Display panel), as Thetis' default
        // "Log Recursive, 120 ms".
        wfAverage = st.value(QStringLiteral("AnanWfAverage"), QStringLiteral("True")).toString()
                    == QLatin1String("True");
        wfAverageMs = std::clamp(st.value(QStringLiteral("AnanWfAverageMs"), 120).toInt(), 20, 1000);
        showAgcLine = st.value(QStringLiteral("AnanShowAgcLine"), QStringLiteral("True")).toString()
                      == QLatin1String("True");
        // Build 1018: the panadapter's ruler and the marker readout (Appearance).
        panCarrierScale = st.value(QStringLiteral("PanScaleCarrier"), QStringLiteral("False")).toString()
                          == QLatin1String("True");
        panScaleAttLna = st.value(QStringLiteral("PanScaleSMeterAttLna"), QStringLiteral("False")).toString()
                         == QLatin1String("True");
        panShowMarkerData = st.value(QStringLiteral("PanShowMarkerData"), QStringLiteral("False")).toString()
                            == QLatin1String("True");
        // Build 1114: the peak bubbles in the filter (Appearance > Meters).
        panMaxInFilter = st.value(QStringLiteral("PanMaxInFilter"), QStringLiteral("False")).toString()
                         == QLatin1String("True");
        panMaxPeaks = std::clamp(st.value(QStringLiteral("PanMaxPeaks"), 1).toInt(), 0, 20);   // build 1123: 0 = none drawn
        panMaxHold = st.value(QStringLiteral("PanMaxHold"), QStringLiteral("False")).toString()
                     == QLatin1String("True");
        panMaxHoldMs = std::clamp(st.value(QStringLiteral("PanMaxHoldMs"), 500).toInt(), 100, 10000);
        panMaxDrop = st.value(QStringLiteral("PanMaxDrop"), QStringLiteral("False")).toString()
                     == QLatin1String("True");
        panMaxDropDbS = std::clamp(st.value(QStringLiteral("PanMaxDropDbS"), 6).toInt(), 1, 60);
        // Build 302 (operator, 11.11: "make the lines on by default"): the
        // default was already on, but a setting saved off before stayed off.
        // Once, on this build, both lines are switched on; the checkboxes in
        // Setup > Receive turn them off again for good.
        if (st.value(QStringLiteral("AnanLinesOnMigrated302")).toString() != QLatin1String("True")) {
            showNoiseLine = true;
            showAgcLine = true;
            st.setValue(QStringLiteral("AnanShowNoiseLine"), QStringLiteral("True"));
            st.setValue(QStringLiteral("AnanShowAgcLine"), QStringLiteral("True"));
            st.setValue(QStringLiteral("AnanLinesOnMigrated302"), QStringLiteral("True"));
            st.save();
        }
        for (int rx = 0; rx < 2; ++rx) {
            binaural[rx] = st.value(binauralKey(rx), QStringLiteral("False")).toString() == QLatin1String("True");
            agcAuto[rx] = st.value(agcAutoKey(rx), QStringLiteral("False")).toString() == QLatin1String("True");
            agcNfOffsetDb[rx] = std::clamp(st.value(agcOffsetKey(rx), kAgcNfOffsetDefaultDb).toInt(),
                                           kAgcNfOffsetMinDb, kAgcNfOffsetMaxDb);
        }
        for (int rx = 2; rx < kAgcUnits; ++rx) {   // build 489: the sub receivers; 491: RX3 / RX4
            agcAuto[rx] = st.value(agcAutoKey(rx), QStringLiteral("False")).toString() == QLatin1String("True");
            agcNfOffsetDb[rx] = std::clamp(st.value(agcOffsetKey(rx), kAgcNfOffsetDefaultDb).toInt(),
                                           kAgcNfOffsetMinDb, kAgcNfOffsetMaxDb);
        }
    }

    // AGC follows the noise floor (operator, 04.11; Thetis "Auto AGC",
    // console.cs tmrAutoAGC_Tick): per receiver, the AGC threshold is the
    // measured noise floor + this offset, so the noise heard in the pauses
    // stays the same whatever the antenna noise and the attenuator do.
    // Manual (off): AGC-T sets the gain as before. Read by Hl2Backend.
    // Thetis' default is +20 on its calibrated display. Here a floor at the
    // AUTO ATT target (-120 dBm) with +20 gives ~101 dB of AGC gain against
    // the 79 dB of the default manual AGC-T 65 -- 22 dB more hiss. +40 keeps
    // today's loudness within 2 dB at the target.
    static constexpr int kAgcNfOffsetDefaultDb = 40;
    static constexpr int kAgcNfOffsetMinDb = -20;
    static constexpr int kAgcNfOffsetMaxDb = 60;
    // Build 489 (operator, 17.11: "NF+ for the sub receivers too, their own
    // threshold with the automatic"): the Auto AGC arrays hold kAgcUnits
    // units -- 0 / 1 the receivers RX1 / RX2 as before, 4 / 5 the sub
    // receivers A' / B' (kAgcSubUnit + their receiver); 2 / 3 RX3 / RX4
    // (build 491).
    static constexpr int kAgcUnits = 6;
    static constexpr int kAgcSubUnit = 4;
    bool agcAuto[kAgcUnits] = {false, false, false, false, false, false};
    int agcNfOffsetDb[kAgcUnits] = {kAgcNfOffsetDefaultDb, kAgcNfOffsetDefaultDb, kAgcNfOffsetDefaultDb,
                                    kAgcNfOffsetDefaultDb, kAgcNfOffsetDefaultDb, kAgcNfOffsetDefaultDb};
    // Written by the backend: the AGC gain the floor law gives now (NaN = none).
    double agcAutoTopDb[kAgcUnits] = {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(),
                                      std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
    // The same gain in AGC-T units (0..100, the manual slider's scale), so the
    // AGC-T slider can show where Auto has put it (as Thetis moves AGC-T);
    // -1 = none. Also the measured floor it came from (NaN = none).
    int agcAutoT[kAgcUnits] = {-1, -1, -1, -1, -1, -1};
    // Written by the backend (06.11): the noise floor in dBm / 500 Hz at the
    // ADC on the meter's calibrated scale (drawn as a line; not corrected for
    // the attenuator), and the receiver's own noise the same way (captured in
    // Setup > Receive; NaN = never captured). AUTO ATT holds the floor at
    // own + the margin.
    // Build 491: four receivers (RX3 / RX4 have a floor and an Auto AGC too).
    double shownFloorDbm[4] = {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(),
                               std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
    double ownFloorDbm[4] = {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(),
                             std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
    // When shownFloorDbm was last written (ms since epoch): the panadapter
    // draws the line only while it is fresh (not after a disconnect).
    qint64 shownFloorAtMs[4] = {0, 0, 0, 0};
    // ADC overload (06.11): when each ADC was last reported clipping (ms
    // since epoch, by the backend), which ADC each receiver listens to, and
    // a test switch (Setup > Receive) that shows the warning without one.
    qint64 adcOverloadAtMs[2] = {0, 0};
    int rxAdc[2] = {0, 0};
    // Build 277: receive ADCs of the radio as driven (by the backend, from
    // the board profile). With one, the ADC1/ADC2 choice is not offered.
    int numAdcs = 2;
    bool protocol1 = false;   // build 439: written by the backend (Dither / Random per ADC only on P2)
    // Build 724: the radio is a Hermes-Lite 2 (written by the backend): the
    // attenuator control is its LNA, shown as gain; no Alex LNA button.
    bool hermesLite = false;
    // ANAN fork build 855: the session's model is the Odyssey-3 (written by
    // the backend): its own PA Level Calibration defaults.
    bool odyssey3 = false;
    // Build 728 (Thetis "Rx Ant" / "Tx Ant", chkRxAnt): the receivers listen
    // on the transmit antenna while this is on and the two differ; the
    // receive antenna chosen is kept. Written by the status bar button, read
    // by the backend. Not remembered across starts (Thetis' is a console
    // toggle).
    bool rxOnTxAnt = false;
    // Build 750 / 751: the step attenuation each ADC has now, dB, as last
    // sent to the radio (receive or transmit: the transmit attenuator, "Full
    // ATT when TX", PureSignal's) -- written by the transport thread
    // (P2Transport::publishAttNow) with every packet that carries it, hence
    // atomic; -1 = nothing sent yet. Read by the RZ3QS branch's ATT
    // indicator in the status bar.
    std::atomic<int> adcAttNowDb[2] = {-1, -1};
    std::atomic<int> attNowSerial{0};   // bumped on every change
    bool adcOverloadTest = false;
    // What the panadapter adds to a per-bin level to draw it (06.11: the
    // referral of a bin to 500 Hz plus the meter's calibration); lines that
    // are mapped on the per-bin scale (the amsq squelch line) add it too.
    double panShiftDb[2] = {0.0, 0.0};
    // Build 1018 (operator, 08.12: "the panadapter's level scale does not
    // match the S-meter"; Appearance > Panadapter, for every radio). The
    // trace is noise-true by default: each point is the noise in 500 Hz, so
    // a steady carrier reads above its power on narrow bins. Two options:
    //  - panCarrierScale: the trace reads a carrier's power on the S-meter's
    //    scale -- the noise is then the noise in the trace's own resolution
    //    (a pixel column, at least a bin), and moves with the zoom;
    //  - panScaleAttLna: the S-meter's ATT / LNA options (Setup > Receive)
    //    apply to the trace as well.
    // panShowMarkerData (Appearance > Meters): next to the cross cursor, the
    // frequency above and, below, the level the S-meter would read on the
    // signal under it.
    bool panCarrierScale = false;
    bool panScaleAttLna = false;
    bool panShowMarkerData = false;
    void setPanScale(bool carrier, bool attLna)
    {
        panCarrierScale = carrier;
        panScaleAttLna = attLna;
        auto& st = AppSettings::instance();
        st.setValue(QStringLiteral("PanScaleCarrier"), carrier ? QStringLiteral("True") : QStringLiteral("False"));
        st.setValue(QStringLiteral("PanScaleSMeterAttLna"), attLna ? QStringLiteral("True") : QStringLiteral("False"));
        st.save();
    }
    // ANAN fork build 1114 (operator, 18.12: "Show Max in Filter -- a bubble
    // at the strongest bin in the filter's passband with its level; see the
    // bubbles in Thetis, it has many settings"): Thetis' peak blobs
    // (display.cs: NumberOfPeakBlobs, ShowPeakBlobsInsideFilterOnly,
    // BlobPeakHold / BlobPeakHoldMS, BlobPeakHoldDrop / PeakBlobFall), inside
    // the active receiver's filter.
    bool panMaxInFilter = false;
    int panMaxPeaks = 1;          // 0..20 bubbles (0: none drawn, the strongest still measured -- build 1123)
    bool panMaxHold = false;      // a bubble keeps its peak ...
    int panMaxHoldMs = 500;       // ... this long
    bool panMaxDrop = false;      // then falls (instead of going) ...
    int panMaxDropDbS = 6;        // ... at this rate
    void setPanMaxInFilter(bool on, int peaks, bool hold, int holdMs, bool drop, int dropDbS)
    {
        panMaxInFilter = on;
        panMaxPeaks = std::clamp(peaks, 0, 20);
        panMaxHold = hold;
        panMaxHoldMs = std::clamp(holdMs, 100, 10000);
        panMaxDrop = drop;
        panMaxDropDbS = std::clamp(dropDbS, 1, 60);
        auto& st = AppSettings::instance();
        st.setValue(QStringLiteral("PanMaxInFilter"), on ? QStringLiteral("True") : QStringLiteral("False"));
        st.setValue(QStringLiteral("PanMaxPeaks"), panMaxPeaks);
        st.setValue(QStringLiteral("PanMaxHold"), hold ? QStringLiteral("True") : QStringLiteral("False"));
        st.setValue(QStringLiteral("PanMaxHoldMs"), panMaxHoldMs);
        st.setValue(QStringLiteral("PanMaxDrop"), drop ? QStringLiteral("True") : QStringLiteral("False"));
        st.setValue(QStringLiteral("PanMaxDropDbS"), panMaxDropDbS);
        st.save();
    }
    void setPanShowMarkerData(bool on)
    {
        panShowMarkerData = on;
        auto& st = AppSettings::instance();
        st.setValue(QStringLiteral("PanShowMarkerData"), on ? QStringLiteral("True") : QStringLiteral("False"));
        st.save();
    }
    // Written by the panadapter: the trace's columns (device pixels) of the
    // receiver's pan; the backend's carrier ruler needs a column's width.
    int panTraceCols[4] = {0, 0, 0, 0};
    // Written by the backend with every spectrum frame, per receiver:
    //  panRulerDb -- what the options above add to the noise-true trace (the
    //    lines drawn on the trace -- noise, AGC gate -- add it to sit on it);
    //  panPointToCarrierDb -- noise-true point -> the S-meter's reading of a
    //    carrier peaking in it (the point's noise bandwidth referred back
    //    from 500 Hz, less the spectrum's tone gain over WDSP's dBFS);
    //  panAttLnaDb -- the S-meter's ATT / LNA terms (Setup > Receive).
    // The marker reads: point - panRulerDb + panPointToCarrierDb + panAttLnaDb.
    double panRulerDb[4] = {0.0, 0.0, 0.0, 0.0};
    double panPointToCarrierDb[4] = {0.0, 0.0, 0.0, 0.0};
    double panAttLnaDb[4] = {0.0, 0.0, 0.0, 0.0};
    // Build 363, written by the backend with every spectrum frame: the part
    // of the VIEW (0..1, left to right) whose bins hold no built-up average
    // yet after a pan move (Hl2Spectrum::unsettledBins). Nothing computed from
    // the trace may count them -- the panadapter's Auto Floor reads this.
    double unsettledViewLo[2] = {0.0, 0.0};
    double unsettledViewHi[2] = {0.0, 0.0};
    qint64 unsettledViewAtMs[2] = {0, 0};
    double agcAutoFloorDbm[kAgcUnits] = {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(),
                                         std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
    // Build 301, written by the backend: the AGC gate as WDSP holds it, in
    // dBm / 500 Hz on the panadapter's ruler (NaN = AGC off / unknown), when
    // it was written, gate + gain (constant for the filter and rate: a gate
    // turns into a gain), and the gain of AGC-T 0 (+0.6 dB per unit).
    double agcGateDbm[4] = {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(),
                            std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
    qint64 agcGateAtMs[4] = {0, 0, 0, 0};
    double agcGatePlusGainDb[4] = {0.0, 0.0, 0.0, 0.0};
    double agcGainAtT0Db[4] = {0.0, 0.0, 0.0, 0.0};
    // Build 307: binaural receive audio per receiver (RX applet BIN), read
    // by the backend (Hl2Backend::ananBinauralStep).
    bool binaural[6] = {false, false, false, false, false, false};   // 2..5 unused (build 489)
    [[nodiscard]] static QString binauralKey(int rx)
    {
        return rx == 1 ? QStringLiteral("AnanRx2Binaural") : QStringLiteral("AnanRx1Binaural");
    }
    // ANAN fork build 717: the applet's graphic EQ (receive [0], transmit
    // [1]), 63 Hz .. 8 kHz in dB, written by MainWindow, pushed by the
    // backend to the receivers' / transmitter's WDSP equaliser whenever
    // graphicEqVersion moves. Not persisted here (EqualizerModel keeps it).
    bool graphicEqOn[2] = {false, false};
    std::array<double, 8> graphicEqDb[2]{};
    unsigned graphicEqVersion = 0;
    void setGraphicEq(int side, bool on, const std::array<double, 8>& db)
    {
        if (side < 0 || side > 1)
            return;
        if (graphicEqOn[side] == on && graphicEqDb[side] == db)
            return;
        graphicEqOn[side] = on;
        graphicEqDb[side] = db;
        ++graphicEqVersion;
    }
    void setBinaural(int rx, bool on)
    {
        if (rx < 0 || rx > 1)
            return;
        binaural[rx] = on;
        auto& st = AppSettings::instance();
        st.setValue(binauralKey(rx), on ? QStringLiteral("True") : QStringLiteral("False"));
        st.save();
    }
    [[nodiscard]] static QString agcAutoKey(int rx)
    {
        if (rx >= kAgcSubUnit)   // build 489
            return rx == kAgcSubUnit + 1 ? QStringLiteral("AnanSub2AgcAuto") : QStringLiteral("AnanSub1AgcAuto");
        if (rx >= 2)   // build 491
            return rx == 3 ? QStringLiteral("AnanRx4AgcAuto") : QStringLiteral("AnanRx3AgcAuto");
        return rx == 1 ? QStringLiteral("AnanRx2AgcAuto") : QStringLiteral("AnanRx1AgcAuto");
    }
    [[nodiscard]] static QString agcOffsetKey(int rx)
    {
        if (rx >= kAgcSubUnit)   // build 489
            return rx == kAgcSubUnit + 1 ? QStringLiteral("AnanSub2AgcNfOffsetDb")
                                         : QStringLiteral("AnanSub1AgcNfOffsetDb");
        if (rx >= 2)   // build 491
            return rx == 3 ? QStringLiteral("AnanRx4AgcNfOffsetDb") : QStringLiteral("AnanRx3AgcNfOffsetDb");
        return rx == 1 ? QStringLiteral("AnanRx2AgcNfOffsetDb") : QStringLiteral("AnanRx1AgcNfOffsetDb");
    }
    void setAgcAuto(int rx, bool on, int offsetDb)
    {
        if (rx < 0 || rx >= kAgcUnits)
            return;
        agcAuto[rx] = on;
        agcNfOffsetDb[rx] = std::clamp(offsetDb, kAgcNfOffsetMinDb, kAgcNfOffsetMaxDb);
        auto& st = AppSettings::instance();
        st.setValue(agcAutoKey(rx), on ? QStringLiteral("True") : QStringLiteral("False"));
        st.setValue(agcOffsetKey(rx), QString::number(agcNfOffsetDb[rx]));
        st.save();
    }

    // S-meter reading (Setup > Receive, operator 03.11), applied to the
    // meter only (not the spectrum): a fixed correction, plus the step
    // attenuator in front of the ADC (the reading refers to the antenna),
    // minus the LNA gain -- only while the LNA is switched on (the LNA
    // button in the panadapter ANT panel, "AnanLna"; operator 04.11).
    double sMeterCorrDb = 0.0;
    bool sMeterUseAtt = false;
    bool sMeterUseLna = false;
    int sMeterLnaGainDb = 0;
    // Detector (Thetis' two receive meter modes): Peak "Signal" (default, as
    // Thetis) or Average "Sig Avg". See Hl2RxDsp::setSMeterPeak.
    bool sMeterPeak = false;   // build 563: Average by default
    void setSMeterDetector(bool peak)
    {
        sMeterPeak = peak;
        auto& st = AppSettings::instance();
        st.setValue(QStringLiteral("AnanSMeterDetector"), peak ? QStringLiteral("Peak") : QStringLiteral("Average"));
        st.save();
    }

    [[nodiscard]] double sMeterOffsetDb(int attDb, bool lnaOn) const
    {
        return sMeterCorrDb + (sMeterUseAtt ? attDb : 0) - ((sMeterUseLna && lnaOn) ? sMeterLnaGainDb : 0);
    }
    void setSMeter(double corrDb, bool useAtt, bool useLna, int lnaGainDb)
    {
        sMeterCorrDb = std::clamp(corrDb, -50.0, 50.0);
        sMeterUseAtt = useAtt;
        sMeterUseLna = useLna;
        sMeterLnaGainDb = std::clamp(lnaGainDb, 0, 99);
        auto& st = AppSettings::instance();
        st.setValue(QStringLiteral("AnanSMeterCorrDb"), QString::number(sMeterCorrDb, 'f', 1));
        st.setValue(QStringLiteral("AnanSMeterUseAtt"), useAtt ? QStringLiteral("True") : QStringLiteral("False"));
        st.setValue(QStringLiteral("AnanSMeterUseLna"), useLna ? QStringLiteral("True") : QStringLiteral("False"));
        st.setValue(QStringLiteral("AnanSMeterLnaGainDb"), QString::number(sMeterLnaGainDb));
        st.save();
    }

    // Written by the backend: which receiver (0 = RX1, 1 = RX2) a pan shows,
    // and whether that receiver owns its ADC's attenuator.
    QHash<QString, int> panRx;
    // The DDC rate in Hz (0 = not connected / not an ANAN). The pan's
    // bandwidth is the display zoom; the rate label shows this.
    int sampleRateHz = 0;
    // MicronSDR branch, build 929 (operator, 30.11: "on the Micron the
    // panorama's edges need no cropping"): the band scope's bins are good to
    // its edges -- the whole span is the widest view (usableSpanFraction()).
    bool micronFullSpan = false;
    // Build 992: the waterfall rows of this backend carry the synthetic noise
    // strip (kMicronWfNoiseStripFrac, at their left) -- the Micron (build
    // 989) and, since build 992, every Hl2Backend radio (ANAN, HL2). The
    // panadapter fills the waterfall where no row reaches from it.
    bool wfNoiseStrip = false;
    // ANAN fork build 1127 (operator, 20.12: "how to show that the protection
    // tripped" -- chosen: a label on the panadapter): written by the backend
    // when the PA protection takes or ends its hold; the panadapters show
    // "HIGH SWR" while it holds. paProtSerial is bumped on every change.
    std::atomic<bool> paProtActive{false};
    std::atomic<int> paProtPercent{100};   // the slider position held to
    std::atomic<int> paProtSwrX100{0};     // the SWR that tripped it, x100
    std::atomic<int> paProtSerial{0};
    // Build 931, written by the backend with every Micron picture: the noise
    // floor of the view as MicronSDR takes it for its automatics -- the 20th
    // percentile of the smoothed band scope bins over the visible band (at
    // least 1024 bins around its middle), display dBm -- and when. The
    // panadapter's Auto Floor / measured floor take it instead of the trace.
    float micronFloorDbm[2] = {-1000.0f, -1000.0f};
    qint64 micronFloorAtMs[2] = {0, 0};
    // Build 932, written by the backend: the Micron band scope's width now
    // (Hz, 48000 .. 1536000; 0 = no Micron session). The panadapter's corner
    // shows it in place of the rate and the zoom (operator, 30.11).
    int micronScopeHz = 0;
    QHash<QString, bool> panOwnsAtt;
    // AUTO requested per receiver, persisted ("AnanRx1AutoAtt" /
    // "AnanRx2AutoAtt"). Whether it may RUN is decided by the backend from
    // the ADC ownership rule when the receiver comes up; the wish is kept.
    bool autoWanted[2] = {false, false};

    void setAutoWanted(int rx, bool on)
    {
        if (rx < 0 || rx > 1)
            return;
        autoWanted[rx] = on;
        AppSettings::instance().setValue(autoKey(rx), on ? QStringLiteral("True")
                                                         : QStringLiteral("False"));
        AppSettings::instance().save();
    }
    [[nodiscard]] static QString autoKey(int rx)
    {
        return rx == 1 ? QStringLiteral("AnanRx2AutoAtt") : QStringLiteral("AnanRx1AutoAtt");
    }

    // The widgets know a pan by the model's neutral id ("0xe1000000"), the
    // backend by its own ("hl2-0"); RadioModel installs the translation
    // (RadioModel::backendPanIdFor). Without it every lookup missed: AUTO
    // ATT never latched, and the slice flag fell back to the slice number.
    std::function<QString(const QString&)> panIdToBackend;
    [[nodiscard]] QString backendPan(const QString& panId) const
    {
        if (panRx.contains(panId) || !panIdToBackend)
            return panId;
        return panIdToBackend(panId);
    }
    [[nodiscard]] int rxForPan(const QString& panId) const { return panRx.value(backendPan(panId), -1); }
    [[nodiscard]] bool ownsAtt(const QString& panId) const { return panOwnsAtt.value(backendPan(panId), true); }

    // Build 299 (operator, 11.11): the Auto AGC level -- the signal noise
    // floor + NF+ -- as a yellow line on the panadapter, draggable (it sets
    // NF+, the same value as the AGC applet's slider). Setup > Receive.
    bool showAgcLine = true;
    void setShowAgcLine(bool on)
    {
        showAgcLine = on;
        auto& st = AppSettings::instance();
        st.setValue(QStringLiteral("AnanShowAgcLine"), on ? QStringLiteral("True") : QStringLiteral("False"));
        st.save();
    }
    // The noise-floor line on the panadapter (Setup > Receive, 06.11).
    bool showNoiseLine = true;
    bool wfAverage = true;     // build 379: GUI thread (the Display panel writes, the backend reads)
    int wfAverageMs = 120;
    void setShowNoiseLine(bool on)
    {
        showNoiseLine = on;
        auto& st = AppSettings::instance();
        st.setValue(QStringLiteral("AnanShowNoiseLine"), on ? QStringLiteral("True") : QStringLiteral("False"));
        st.save();
    }
    // The receiver's own noise per ADC (operator, 06.11: on 40 m the antenna
    // noise is far above it even at ATT 31 dB, so it cannot be measured on
    // the air). Captured on request (Setup > Receive) with the antenna
    // disconnected, at ATT 31 dB; dBm / 500 Hz at the ADC, WITHOUT the
    // meter's calibration. The GUI sets ownNoiseCaptureRequested; the
    // backend measures, stores the key and writes ownNoiseStatus.
    bool ownNoiseCaptureRequested = false;
    QString ownNoiseStatus;
    [[nodiscard]] static QString ownNoiseKey(int adc)
    {
        return adc == 1 ? QStringLiteral("AnanOwnNoiseDbmAdc2") : QStringLiteral("AnanOwnNoiseDbmAdc1");
    }
    [[nodiscard]] static QString ownNoiseDateKey(int adc)
    {
        return adc == 1 ? QStringLiteral("AnanOwnNoiseDateAdc2") : QStringLiteral("AnanOwnNoiseDateAdc1");
    }

    // AppSettings keys of the AUTO ATT margin per receiver: how many dB the
    // band noise is held above the receiver's own noise (06.11; it replaced
    // the absolute "AnanAutoAttTargetDbm"). The receiver's own noise then
    // costs 10 log10(1 + 10^(-margin/10)) dB of sensitivity: +3 dB 1.8,
    // +6 dB 1.0, +10 dB 0.4, +20 dB 0.04.
    static constexpr int kAutoAttMarginDefaultDb = 10;
    static constexpr int kAutoAttMarginMaxDb = 30;
    [[nodiscard]] static QString autoAttMarginKey(int rx)
    {
        return rx == 1 ? QStringLiteral("AnanAutoAttMarginDbRx2")
                       : QStringLiteral("AnanAutoAttMarginDb");
    }

    // ANAN fork build 295 (operator, 11.11: users could not make sense of
    // capturing the receiver's own noise; "the base is the S-meter reading,
    // calibrated by the user or not -- it must work either way"; as in
    // MicronSDR): the AUTO attenuator holds the noise floor at an absolute
    // level, dBm / 500 Hz at the ADC on the S-meter's calibration, per
    // receiver. The receiver's own noise is found by the attenuator itself
    // (a step that no longer lowers the floor is taken back).
    static constexpr int kAutoAttTargetDefaultDbm = -120;
    static constexpr int kAutoAttTargetMinDbm = -150;
    static constexpr int kAutoAttTargetMaxDbm = -60;
    [[nodiscard]] static QString autoAttTargetKey(int rx)
    {
        return rx == 1 ? QStringLiteral("AnanAutoAttNfTargetDbmRx2")
                       : QStringLiteral("AnanAutoAttNfTargetDbm");
    }
};

// Build 929: the part of the rate the widest view takes -- kUsableSpanFraction
// on the ANAN (its DDC filter's roll-off), all of it on the Micron-TRX.
inline double usableSpanFraction()
{
    return AnanUiState::instance().micronFullSpan ? 1.0 : kUsableSpanFraction;
}

}  // namespace AetherSDR::anan
