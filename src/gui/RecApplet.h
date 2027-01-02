#pragma once

// ANAN fork build 1240 (operator, 02.01: "a switchable REC Recorder applet:
// about 10 buttons that record the signal going to the modulator as WAV and
// play it on the air; voice modes only; the usual record / play icons").
//
// The recorder is the program's own local voice keyer (LocalVoiceKeyer, held
// by VoiceKeyerController): it records the transmit microphone after the voice
// chain (AudioEngine's final TX monitor -- what is handed to the modulator)
// into WAV files, one per slot, and plays a slot on the air through the
// transmit path, keying and releasing the transmitter itself. Until now it was
// reachable only from the status bar's DVK indicator, which this fork hides.
// This applet drives the same keyer (VoiceKeyer interface): ten slots, each
// with a record button (a red dot; a square while recording) and a play
// button (a triangle; a square while on the air); the right-click menu
// listens to a slot on the loudspeaker, renames or clears it. Playing is
// allowed only while the transmitting receiver is in a voice mode.
// Build 1242: a filled slot is protected -- its record button stays off
// until the recording is cleared; clearing keeps the slot's name.

#include <QElapsedTimer>
#include <QPointer>
#include <QString>
#include <QWidget>

class QLabel;
class QPushButton;
class QTimer;

namespace AetherSDR {

class RadioModel;
class VoiceKeyer;

class RecApplet : public QWidget {
    Q_OBJECT

public:
    explicit RecApplet(QWidget* parent = nullptr);

    void setRadioModel(RadioModel* model) { m_model = model; }
    // The keyer to drive (VoiceKeyerController::bound()); again whenever the
    // controller rebinds.
    void setKeyer(VoiceKeyer* keyer);
    // View > Appearance > Title Bar > REC Applet: off stops what is running.
    void setFeatureEnabled(bool on);

    static constexpr int kSlots = 10;

private:
    void buildUI();
    void refresh();
    void onRecClicked(int id);
    void onPlayClicked(int id);
    void slotMenu(int id, const QPoint& globalPos);
    void renameSlot(int id);
    void saveSlotAs(int id);                       // build 1245
    void loadSlot(int id);                         // build 1245
    [[nodiscard]] QString lastDir() const;         // build 1245
    void rememberDir(const QString& filePath);     // build 1245
    void tick();
    void setStatusText(const QString& text, bool error);
    [[nodiscard]] int durationMs(int id) const;
    [[nodiscard]] QString slotName(int id) const;
    [[nodiscard]] bool voiceModeNow() const;

    RadioModel* m_model{nullptr};
    QPointer<VoiceKeyer> m_keyer;

    QLabel*      m_nameLbl[kSlots]{};
    QPushButton* m_recBtn[kSlots]{};
    QPushButton* m_playBtn[kSlots]{};
    QLabel*      m_status{nullptr};
    QTimer*      m_timer{nullptr};
    QElapsedTimer m_elapsed;     // of the operation running
    int m_elapsedId{-1};
    int m_lastStatus{-1};
    bool m_featureOn{true};
    QString m_note;              // the last refusal / failure, until the next action
    bool m_noteError{false};
};

} // namespace AetherSDR
