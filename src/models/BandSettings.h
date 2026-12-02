#pragma once

#include "BandDefs.h"

#include <QObject>
#include <QMap>
#include <QString>

namespace AetherSDR {

// Snapshot of all per-band settings that should be saved/restored.
struct BandSnapshot {
    // Slice settings
    double  frequencyMhz{0.0};
    QString mode;
    QString rxAntenna;
    int     filterLow{0};
    int     filterHigh{0};
    QString agcMode;
    int     agcThreshold{0};

    // Panadapter/display settings (client-side only — bandwidth and center
    // are radio-authoritative and must NOT be saved/restored here)
    int    rfGain{0};
    bool   wnbOn{false};
    int    wnbLevel{50};
    float  minDbm{-130.0f};
    float  maxDbm{-40.0f};
    float  spectrumFrac{0.40f};

    bool isValid() const { return frequencyMhz > 0.0; }
};

// Manages per-band settings persistence.
// Stores a BandSnapshot for each band the user has visited.
class BandSettings : public QObject {
    Q_OBJECT

public:
    explicit BandSettings(QObject* parent = nullptr);

    // Frequency → band name lookup ("20m", "GEN", etc.)
    // Checks amateur band ranges; returns "GEN" if no match.
    static QString bandForFrequency(double freqMhz);

    // Band name → BandDef. Returns kGenBand if not found.
    static const BandDef& bandDef(const QString& name);

    // ANAN fork build 950: the broadcast (SWL) bands (kSwlBands).
    // The SWL button is shown (Appearance > Title Bar > Show SWL Button):
    // set by MainWindow at start and when the box changes; read by the band
    // panel, the Band applet and the band memory. GUI thread only.
    static bool swlEnabled() { return s_swlEnabled; }
    static void setSwlEnabled(bool on) { s_swlEnabled = on; }
    // Build 951: Appearance > Bottom Panel > Show SWL Bands (the bottom
    // bar's broadcast-band buttons). Either this or the SWL button gives the
    // broadcast bands their own memory (memoryBandForFrequency).
    static bool swlBottomEnabled() { return s_swlBottomEnabled; }
    static void setSwlBottomEnabled(bool on) { s_swlBottomEnabled = on; }
    // The SWL band holding the frequency, or "" (amateur bands not checked).
    static QString swlBandForFrequency(double freqMhz);
    // The kSwlBands entry of that name, or nullptr.
    static const BandDef* swlBandDef(const QString& name);
    static bool isSwlBand(const QString& name) { return swlBandDef(name) != nullptr; }
    // The band whose memory a frequency belongs to: bandForFrequency(), and
    // where that is GEN, the SWL band while the SWL button or the bottom
    // bar's SWL bands are shown.
    static QString memoryBandForFrequency(double freqMhz);

    // Save/load a single band's state in memory.
    void saveBandState(const QString& bandName, const BandSnapshot& snap);
    BandSnapshot loadBandState(const QString& bandName) const;
    bool hasSavedState(const QString& bandName) const;

    // Persist all in-memory state to disk (deprecated — see issue #9).
    void saveToFile() const;
    // Load from disk into memory.
    void loadFromFile();

    // Current band tracking.
    QString currentBand() const { return m_currentBand; }
    void setCurrentBand(const QString& band) { m_currentBand = band; }

private:
    static inline bool s_swlEnabled = false;   // build 950
    static inline bool s_swlBottomEnabled = false;   // build 951
    QMap<QString, BandSnapshot> m_bandStates;
    QString m_currentBand;
};

} // namespace AetherSDR
