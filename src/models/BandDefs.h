#pragma once

#include <array>
#include <cstddef>
#include <string_view>

namespace AetherSDR {

struct BandDef {
    const char* name;        // "20m", "40m", "GEN", "WWV"
    double lowMhz;           // inclusive lower edge
    double highMhz;          // inclusive upper edge
    double defaultFreqMhz;   // default tune frequency
    const char* defaultMode; // "USB", "LSB", "CW", "AM"
};

// Amateur radio bands (ARRL band plan, US allocation)
inline constexpr BandDef kBands[] = {
    {"2200m",  0.1357,   0.1378,   0.1375,  "CW"},
    {"630m",   0.472,    0.479,    0.475,   "CW"},
    {"160m",   1.800,    2.000,    1.900,   "LSB"},
    {"80m",    3.500,    4.000,    3.800,   "LSB"},
    // 60m spans the FCC encompassing range (47 CFR §97.303): 5330.5 kHz (start of
    // the 5332 channel's 2.8 kHz slot) to 5406.4 kHz (end of the 5405 slot; the
    // last 100 Hz is USB headroom). Do not raise highMhz:
    // RadioModel::txFilterFrequencyLimitMessage() gates PTT on it (#4723).
    // Pinned by tests/band_edges_test.cpp.
    {"60m",    5.3305,   5.4064,   5.357,   "USB"},
    {"40m",    7.000,    7.300,    7.200,   "LSB"},
    {"30m",   10.100,   10.150,   10.125,   "DIGU"},
    {"20m",   14.000,   14.350,   14.225,   "USB"},
    {"17m",   18.068,   18.168,   18.130,   "USB"},
    {"15m",   21.000,   21.450,   21.300,   "USB"},
    {"12m",   24.890,   24.990,   24.950,   "USB"},
    {"10m",   28.000,   29.700,   28.400,   "USB"},
    {"6m",    50.000,   54.000,   50.150,   "USB"},
    // VHF/UHF — for XVTR band stack matching (#346, #695)
    {"4m",    70.000,   70.500,   70.200,   "USB"},
    {"2m",   144.000,  148.000,  144.200,   "USB"},
    {"1.25m",222.000,  225.000,  222.100,   "USB"},
    {"440",  420.000,  450.000,  432.100,   "FM"},
    {"33cm", 902.000,  928.000,  903.100,   "FM"},
    {"23cm",1240.000, 1300.000, 1296.100,   "USB"},
    // Microwave / weak-signal — transverter bands (defaults = SSB/CW calling freqs)
    {"13cm",2300.000, 2450.000, 2304.100,   "USB"},
    {"9cm", 3300.000, 3500.000, 3456.100,   "USB"},
    {"5cm", 5650.000, 5925.000, 5760.100,   "USB"},
    {"3cm",10000.000,10500.000,10368.100,   "USB"},
};

inline constexpr int kBandCount = static_cast<int>(std::size(kBands));

// Special bands — not auto-detected from frequency
inline constexpr BandDef kWwvBand = {"WWV", 0.0, 0.0, 10.000, "AM"};
inline constexpr BandDef kGenBand = {"GEN", 0.0, 54.0, 0.500, "AM"};

// ANAN fork build 950: the broadcast (SWL) bands of the band panel's SWL page,
// as Thetis has them (clsBandStackManager.cs: frequencyData() for the regions
// other than US / Extended; the default frequency is the first entry of each
// band in AddBandStackSWL(), all SAM). Receive only. Not auto-detected by
// BandSettings::bandForFrequency(); BandSettings::memoryBandForFrequency()
// gives them, below the amateur bands, while the SWL button is shown.
inline constexpr BandDef kSwlBands[] = {
    {"LMF",   0.200,  1.800,  0.560, "SAM"},
    {"120m",  2.300,  3.000,  2.400, "SAM"},
    {"90m",   3.000,  3.500,  3.300, "SAM"},
    {"61m",   4.100,  5.060,  4.700, "SAM"},
    {"49m",   5.060,  7.200,  5.600, "SAM"},
    {"41m",   7.200,  9.000,  7.310, "SAM"},
    {"31m",   9.000,  9.990,  9.100, "SAM"},
    {"25m",  11.600, 13.570, 11.700, "SAM"},
    {"22m",  13.570, 13.870, 13.600, "SAM"},
    {"19m",  15.100, 17.000, 15.200, "SAM"},
    {"16m",  17.000, 18.000, 17.500, "SAM"},
    {"14m",  18.000, 21.000, 18.900, "SAM"},
    {"13m",  21.000, 25.000, 21.500, "SAM"},
    {"11m",  25.000, 28.000, 25.700, "SAM"},
};

inline constexpr int kSwlBandCount = static_cast<int>(std::size(kSwlBands));

} // namespace AetherSDR
