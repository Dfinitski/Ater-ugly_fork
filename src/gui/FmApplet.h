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
// (build 1235: the Beep check box -- a beep of the set length at the start of
// every FM transmission; it never keys the transmitter itself).
// The repeater offset: Simplex / minus / plus, a standard offset or one's
// own (kHz), REV (listen on the repeater's input).
// Build 1236: six profiles per band -- 10 m and 6 m up -- each a repeater's
// settings (offset, direction, tones, deviation, beep); a click recalls one,
// a long press or the right-click menu saves the current settings into it.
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

    void setRadioModel(RadioModel* model);
    // Unused since build 1235 (the beep no longer keys the transmitter); kept
    // for MainWindow's wiring.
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
    void onTransmitting(bool tx);   // build 1235: the beep at key-down
    void end1750Now();
    static QString bandKeyFor(double hz);
    // Build 1236: the profiles.
    static bool profileBand(const QString& band);
    QString profileKey(int i) const;
    void profileClicked(int i);
    void profileMenu(int i, const QPoint& pos);
    void saveProfile(int i);
    void recallProfile(int i);
    void renameProfile(int i);
    void clearProfile(int i);
    void setActiveProfile(int i);
    void refreshProfiles();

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
    QCheckBox*   m_beepCheck{nullptr};   // build 1235 (was the BEEP 1750 button)
    QSpinBox*    m_1750MsSpin{nullptr};
    QSpinBox*    m_1750PctSpin{nullptr};
    // Repeater
    QPushButton* m_simplexBtn{nullptr};
    QPushButton* m_minusBtn{nullptr};
    QPushButton* m_plusBtn{nullptr};
    QComboBox*   m_offsetCombo{nullptr};
    QDoubleSpinBox* m_offsetSpin{nullptr};
    QPushButton* m_revBtn{nullptr};
    // Build 1236: the profiles (was the per-band memory check box).
    static constexpr int kProfiles = 6;
    QLabel*      m_profHead{nullptr};
    QPushButton* m_profBtn[kProfiles]{};
    QTimer*      m_holdTimer{nullptr};
    int          m_holdIndex{-1};
    bool         m_holdFired{false};
    int          m_activeProfile{-1};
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
    // The 1750 Hz beep is on the air.
    bool m_1750On{false};
    bool m_featureOn{true};   // build 1235: the Appearance check box
};

} // namespace AetherSDR
