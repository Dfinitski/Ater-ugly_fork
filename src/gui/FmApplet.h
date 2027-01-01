#pragma once

// ANAN fork build 1230 (operator, 31.12): the FM applet -- for repeaters, as a
// rule through a transverter.
//
// Receive: the CTCSS tone squelch (the audio opens only while the chosen
// tone is heard; WDSP fmd.c, this fork's patch), the tone notch (the tone
// taken out of the loudspeaker), and a scan that tells which standard tone a
// station sends (Use takes it for the squelch).
// Transmit: the CTCSS tone (the receive tone, or its own) and its level, the
// deviation (5 or 2.5 kHz, for receive too), and the 1750 Hz call tone
// (held: keys the transmitter if it is not on the air, for at least the set
// time).
// The repeater offset: Simplex / minus / plus, a standard offset or one's
// own (kHz), REV (listen on the repeater's input), remembered per band.
// The transmit frequency with the offset is checked by the backend: it must
// be inside the amateur band of the band plan on the radio's own bands, on
// the same transverter through one, and in the band of the receive frequency
// (Hl2Backend::fmOffsetBandOk) -- or transmit is refused, and the applet says
// why.
//
// The options are AppSettings (core/backends/anan/AnanFmState.h); the
// backend reads them on its 300 ms tick, and at once on "anan.fm".

#include <QString>
#include <QWidget>

#include <functional>
#include <utility>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTimer;

namespace AetherSDR {

class RadioModel;

class FmApplet : public QWidget {
    Q_OBJECT

public:
    explicit FmApplet(QWidget* parent = nullptr);

    void setRadioModel(RadioModel* model) { m_model = model; }
    // Keys / unkeys the transmitter for the 1750 Hz burst (the TX applet's MOX).
    void setMoxFunction(std::function<void(bool)> fn) { m_mox = std::move(fn); }
    // Moves the transmitting receiver by deltaHz (REV).
    void setRetuneFunction(std::function<void(double)> fn) { m_retune = std::move(fn); }
    // Build 1234: View > Appearance > Title Bar > FM Applet (AppletPanel::setFmVisible).
    void setFeatureEnabled(bool on);

private:
    void buildUI();
    void loadSettings();
    void saveSettings();
    void pushNow(bool with1750 = false);
    void poll();
    void setDirection(int dir, bool fromUser);
    void setOffsetHz(double hz, bool fromUser);
    void offsetPresetChosen(int index);
    void syncOffsetCombo();
    void syncEnables();
    void toggleReverse();
    void start1750();
    void stop1750();
    void end1750Now();
    void saveBandMemory();
    void loadBandMemory(const QString& band);
    static QString bandKeyFor(double hz);

    RadioModel* m_model{nullptr};
    std::function<void(bool)> m_mox;
    std::function<void(double)> m_retune;

    QPushButton* m_dev5Btn{nullptr};
    QPushButton* m_dev25Btn{nullptr};
    // Receive
    QPushButton* m_rxSqlBtn{nullptr};
    QComboBox*   m_rxToneCombo{nullptr};
    QLabel*      m_rxLamp{nullptr};
    QCheckBox*   m_notchCheck{nullptr};
    QPushButton* m_scanBtn{nullptr};
    QLabel*      m_heardLabel{nullptr};
    QPushButton* m_useBtn{nullptr};
    // Transmit
    QPushButton* m_txCtcssBtn{nullptr};
    QComboBox*   m_txToneCombo{nullptr};
    QCheckBox*   m_sameAsRxCheck{nullptr};
    QSpinBox*    m_tonePctSpin{nullptr};
    QPushButton* m_1750Btn{nullptr};
    QSpinBox*    m_1750MsSpin{nullptr};
    QSpinBox*    m_1750PctSpin{nullptr};
    // Repeater
    QPushButton* m_simplexBtn{nullptr};
    QPushButton* m_minusBtn{nullptr};
    QPushButton* m_plusBtn{nullptr};
    QComboBox*   m_offsetCombo{nullptr};
    QDoubleSpinBox* m_offsetSpin{nullptr};
    QPushButton* m_revBtn{nullptr};
    QCheckBox*   m_perBandCheck{nullptr};
    QLabel*      m_readout{nullptr};
    QLabel*      m_status{nullptr};

    QTimer* m_pollTimer{nullptr};
    QTimer* m_1750Timer{nullptr};
    bool m_loading{false};
    int m_dir{0};
    double m_offsetHz{600'000.0};
    bool m_reverse{false};
    QString m_bandKey;
    double m_heardHz{0.0};
    // The 1750 Hz burst: on the air, keyed by us, the minimum time not over
    // yet, the button released.
    bool m_1750On{false};
    bool m_1750Keyed{false};
    bool m_1750MinRunning{false};
    bool m_1750Released{false};
};

} // namespace AetherSDR
