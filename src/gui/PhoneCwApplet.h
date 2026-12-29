#pragma once

#include <QWidget>
#include <QPointer>
#include <QJsonObject>
#include <QString>
#include <functional>

class QPushButton;
class QLabel;
class QLineEdit;
class QSlider;
class QComboBox;
class QStackedWidget;

namespace AetherSDR {

class HGauge;
class AppletZoom;
class SliceModel;
class TransmitModel;

enum class MicMeterSessionState {
    Disconnected,
    Connected,
};

// P/CW applet — mode-aware panel that shows Phone controls (default) or CW
// controls when the active slice is in CW/CWL mode.  Both sub-panels live
// inside a QStackedWidget beneath a shared "P/CW" title bar.
class PhoneCwApplet : public QWidget {
    Q_OBJECT

public:
    // Narrow the mic-source dropdown to PC on a radio whose input this client
    // cannot choose (capability hasSelectableMicInputs). Idempotent.
    void setSelectableMicInputs(bool selectable);
    // Show or hide the mic-level gauge. False on a radio that defines no
    // microphone-peak meter at all — the face would be permanently at its floor
    // and read as a fault rather than as an absence.
    void setMicLevelMeterState(MicMeterSessionState session, bool available);
    void setDaxVisible(bool visible);
    void setCompressionMaximumDb(float maximum);
    void setCwControlLimits(int minWpm, int maxWpm, int minPitchHz,
                           int maxPitchHz, int pitchStepHz);
    void setSpeechProcessorPresentation(const QString& label, int maximum);
    explicit PhoneCwApplet(QWidget* parent = nullptr);

    void setTransmitModel(TransmitModel* model);

    // Build 405 (operator, 14.11): microphone profiles -- four buttons under
    // the applet, a set of four for each group of modes (SSB, AM, FM, FDV).
    // A profile is the whole path from the microphone to the modulator: the
    // source, MIC gain, +20 dB, PROC and its level, the transmit filter cuts
    // and the AetherTX chain. Right click: "Save current"; click: apply. The
    // group follows the transmitting receiver's mode (MainWindow); on a
    // change of group the profile used last in it is applied.
    void setMicProfileGroup(const QString& group);   // "SSB" / "AM" / "FM" / "FDV" / "" (none)
    std::function<QJsonObject()> captureAetherTx;             // set by MainWindow
    std::function<void(const QJsonObject&)> applyAetherTx;
    // Build 414 (operator, 15.11): the equalizers are part of a profile too.
    // ANAN fork build 999 (operator, 06.12): the transmit side only -- the
    // 8-band EQ applet's TX enable and bands; the receive side went to the
    // AeR presets of the bottom bar. Set by MainWindow.
    std::function<QJsonObject()> captureEq;
    std::function<void(const QJsonObject&)> applyEq;

    // ANAN fork build 999 (operator, 06.12: "the Mic applet's profiles and
    // the AeTX profiles of the bottom bar are the same thing and keep only
    // what concerns the transmitter"). Build 1000: the RZ3QS branch only
    // (the FreeDV text field reads RZ3QS); for everybody else the profiles
    // are as before 999. In the branch AeT1..AeT4 are these four buttons of
    // the current group. A click on an unlit profile applies it (the own
    // settings kept apart when none was lit, "MicProfileBase_<group>"); a
    // click on the lit one gives the own settings back and lights none.
    void profileClicked(int slot) { recallMicProfile(slot, true); }   // 0..3
    void profileSave(int slot) { saveMicProfile(slot); }
    [[nodiscard]] QString profileGroup() const { return m_profileGroup; }
    [[nodiscard]] int litProfile() const;              // 1..4, 0 = none
    [[nodiscard]] bool profileSaved(int slot) const;   // 0..3
    std::function<void()> profilesChanged;   // the buttons' state changed (MainWindow: AeT)
    void setTransmitControlsAvailable(bool available);

    // Bind the active slice.  TransmitModel is radio-global TX state; APF is a
    // per-slice receive filter, so the CW panel needs the slice itself to drive
    // its APF row (#4879).  Re-binding disconnects the previous slice first —
    // AppletPanel::setSlice is called on every active-slice change, so a
    // connect-only binding stacked a duplicate handler each time the operator
    // returned to a slice they had used before.
    void setSlice(SliceModel* slice);

    // Does the attached radio run a CW audio peaking filter in firmware?
    // Gates the APF row, whose only effect is `slice set <n> apf=` — a Flex
    // verb, not "any radio-side DSP". hasRadioSideDsp is too coarse: Icom
    // declares that true for NR/NB/notch and has no APF register. Pushed from
    // MainWindow::applyCapabilitiesToUi off RadioModel::hasAudioPeakingFilter(),
    // which is permissive while disconnected so the row does not blink off
    // on a Flex unplug.
    void setHasAudioPeakingFilter(bool has);

    // Whether this session's radio publishes an ALCGAIN meter (only HL2 does);
    // gates the ALC Gain gauge. Pushed from applyCapabilitiesToUi off
    // MeterModel::hasAlcGainMeter() and again on meter-definition changes,
    // since meters are defined after capabilities publish. Not permissive while
    // disconnected.
    void setHasAlcGainMeter(bool has);
    // ANAN fork build 758: while the multi meter is up (AppletPanel), the
    // Compression and ALC gauges -- its COMP and ALC rows -- are hidden and
    // the applet shrinks to suit; shown again when it is not. Build 766:
    // ALC Gain too, and only with the meter's "Hide duplicate gauges".
    void setMultiMeterShown(bool shown);

    // ANAN fork build 1074 (operator, 15.12: VOX for the openHPSDR radios; the
    // settings in the Mic applet, shown by View > Appearance > "Show VOX
    // Settings"). The VOX row's state, read by MainWindow's VOX
    // (MainWindow::voxOnMicLevel). VOX itself starts off at every program
    // start and goes off when the row is hidden.
    void setVoxSettingsShown(bool shown);
    [[nodiscard]] bool voxEnabled() const;
    [[nodiscard]] int voxThresholdDb() const;   // dBFS on the Level gauge
    [[nodiscard]] int voxHangMs() const;
    [[nodiscard]] bool antiVoxEnabled() const;
    [[nodiscard]] int antiVoxDb() const;        // the mic must beat the receive audio by this
    // Lights the VOX button's "keyed" look while VOX holds the transmitter.
    void setVoxKeyed(bool keyed);

signals:
    // Build 1074: the VOX button.
    void voxToggled(bool on);
    void micLevelChanged(int level);  // slider value 0-100

    // Local CW sidetone — generated client-side by AudioEngine, independent
    // of the radio's DAX-fed sidetone.  MainWindow connects these to the
    // AudioEngine's CwSidetoneGenerator instance.
    // The single Sidetone toggle and volume slider drive both the radio's
    // DAX-fed sidetone and the local PortAudio-fed sidetone.  Pitch always
    // follows the radio's cw_pitch (no separate override).
    void sidetoneEnabledChanged(bool on);
    void sidetoneVolumeChanged(int pct);     // 0..100

public slots:
    // Build 407: the stored microphone profiles were replaced as a whole (a TX
    // profile of Radio Setup was applied) -- show the buttons anew.
    void micProfilesReloaded() { refreshProfileButtons(); }
    // Phone meters (mic level / compression)
    void updateMeters(float micLevel, float compLevel,
                      float micPeak, float compPeak);
    void updateCompression(float compPeak);

    // The gain the transmitter's ALC is applying, in dB (0 = unity). A
    // different reading from updateAlc() below, not a second scaling of it:
    // that one is the post-ALC LEVEL, which sits near the ALC's target however
    // the operator has set their gain, and this is how hard the stage is
    // working to put it there — the half that answers "is the ALC holding, and
    // by how much" when a transmission goes out quiet.
    void updateAlcGain(float gainDb);
    // Clear immediately to the face floor on unkey, disconnect or invalidation.
    // A missing reading must not animate through apparently measured gains.
    void resetAlcGain();

    // Notify the applet when RADE mode activates/deactivates so the mic level
    // slider and meter behave correctly (client-side gain + RX metering).
    void setRadeActive(bool on);
    // Build 350: the ALC gauge shows the speech level into the FreeDV encoder
    // while FreeDV is on, and is labelled MOD then.
    void setAlcGaugeAsMod(bool mod);

    // CW meter (ALC 0–100)
    void updateAlc(float alc);
    void setAlcMeterUnit(const QString& unit);
    void resetAlc();

    // Switch between Phone and CW sub-panels based on slice mode.
    void setMode(const QString& mode);

    // ANAN fork build 1215: popped out (a window or the canvas), the whole
    // applet scales with the width it is given -- fonts, controls, gauges,
    // spacing (AppletZoom); docked it is exactly as before.
    void setFloating(bool floating);

protected:
    bool eventFilter(QObject* obj, QEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;      // build 1215
    QSize minimumSizeHint() const override;            // build 1215

private:
    // Build 1215: the scale for the width now (1 docked), applied a turn later.
    void scheduleZoom();
    void applyZoom();
    AppletZoom* m_zoom{nullptr};
    bool m_zoomFloating{false};
    bool m_zoomPending{false};

    void buildPhonePanel();
    void buildCwPanel();
    void syncPhoneFromModel();
    void syncCwFromModel();
    void syncApfFromSlice();
    void applyLevelMeterReceiveGate();
    void resetLevelMeter();

    TransmitModel* m_model{nullptr};
    // QPointer, not a raw pointer: MainWindow calls setSlice(nullptr) from
    // onSliceRemoved, by which point the outgoing SliceModel is already
    // deleteLater'd — disconnecting through a dangling raw pointer would be a
    // use-after-free on any path that drains the event loop first.
    QPointer<SliceModel> m_slice;
    QStackedWidget* m_stack{nullptr};
    QWidget* m_phonePanel{nullptr};
    QWidget* m_cwPanel{nullptr};

    // ── Phone sub-panel widgets ──────────────────────────────────────────

    HGauge* m_levelGauge{nullptr};
    MicMeterSessionState m_micLevelMeterSession{MicMeterSessionState::Disconnected};
    bool m_micLevelMeterAvailable{true};
    HGauge* m_compGauge{nullptr};
    // Phone panel only, beside Compression — the two gauges that report what
    // the transmit chain is DOING to the operator's audio, as opposed to the
    // Level and ALC gauges above and below them, which report levels. Not
    // mirrored onto the CW panel the way the ALC gauge is: the remedy this
    // meter points at is the mic slider, which is a Phone control.
    HGauge* m_alcGainGauge{nullptr};
    // Hidden until a radio says it publishes the meter — see
    // setHasAlcGainMeter(). False by default so the gauge is built hidden and
    // a family that never publishes ALCGAIN gets the panel it had before.
    bool m_hasAlcGainMeter{false};
    bool m_multiMeterShown{false};   // build 758/766

    QComboBox* m_micProfileCombo{nullptr};

    // Build 405: the profile buttons.
    QPushButton* m_profileBtn[4]{};
    QString m_profileGroup;
    bool m_profileGroupSeen{false};
    bool m_txFilterFdvLocked{false};   // build 422
    [[nodiscard]] QJsonObject captureMicProfile() const;
    void applyMicProfile(const QJsonObject& p);
    void saveMicProfile(int slot);
    void recallMicProfile(int slot, bool byOperator);
    void refreshProfileButtons();
    [[nodiscard]] QString profileKey(int slot) const;
    [[nodiscard]] QString profileLastKey() const;   // build 999
    [[nodiscard]] QString profileBaseKey() const;   // build 999

    QComboBox*   m_micSourceCombo{nullptr};
    bool          m_selectableMicInputs{true};
    QSlider*     m_micLevelSlider{nullptr};
    QLabel*      m_micLevelLabel{nullptr};
    QPushButton* m_accBtn{nullptr};

    QPushButton* m_procBtn{nullptr};
    QSlider*     m_procSlider{nullptr};   // capability-shaped: presets or 0..maximum
    QLabel*      m_procLowLabel{nullptr};
    QLabel*      m_procMidLabel{nullptr};
    QLabel*      m_procHighLabel{nullptr};
    QLabel*      m_procValueLabel{nullptr};  // continuous COMP only
    QPushButton* m_daxBtn{nullptr};

    QPushButton* m_monBtn{nullptr};
    QPushButton* m_dupBtn{nullptr};   // ANAN-100D port: duplex (AnanDuplex)
    QSlider*     m_monSlider{nullptr};
    QLabel*      m_monLabel{nullptr};
    // ANAN-100D port: TX filter cuts (the Phone applet that had them is
    // removed from this build).
    QSlider*     m_txLowSlider{nullptr};
    QLabel*      m_txLowLabel{nullptr};
    QSlider*     m_txHighSlider{nullptr};
    QLabel*      m_txHighLabel{nullptr};
    void syncTxFilterFromModel();

    // ── ALC gauges (mirrored across both Phone and CW panels) ───────────
    // Both gauges read from the same MeterModel::swAlcChanged source so
    // operators see the post-software-ALC peak (dBFS) in whichever
    // panel is active for the current mode.
    HGauge*      m_alcGaugePhone{nullptr};
    HGauge*      m_alcGaugeCw{nullptr};

    // ── CW sub-panel widgets ─────────────────────────────────────────────

    QSlider*     m_delaySlider{nullptr};
    QLineEdit*   m_delayEdit{nullptr};

    QSlider*     m_speedSlider{nullptr};
    QLineEdit*   m_speedEdit{nullptr};

    QPushButton* m_sidetoneBtn{nullptr};
    QSlider*     m_sidetoneSlider{nullptr};
    QLineEdit*   m_sidetoneEdit{nullptr};

    QSlider*     m_cwPanSlider{nullptr};

    QPushButton* m_breakinBtn{nullptr};
    QPushButton* m_iambicBtn{nullptr};
    QPushButton* m_holdDelayBtn{nullptr};   // "Hold Delay" — opt-in, AppSettings-backed
    // Renders the three states of the Hold Delay toggle (off / on-and-holding /
    // on-but-holding-nothing) in style, tooltip and accessible description.
    void updateHoldDelayAffordance();

    QString m_alcMeterUnit{QStringLiteral("dBFS")};
    float m_compressionMaximumDb{30.0f};   // ANAN fork build 742
    int m_pitchMinHz{100};
    int m_pitchMaxHz{6000};
    int m_pitchStepHz{10};
    void commitCwPitch(int value);
    QSlider*     m_pitchSlider{nullptr};
    QLineEdit*   m_pitchEdit{nullptr};

    // APF — per-slice CW audio peaking filter, mirroring the VfoWidget DSP-tab
    // pair.  Both surfaces drive the same SliceModel, so they stay in sync
    // without any bridging between them (#4879).
    QWidget*     m_apfRow{nullptr};   // container, so the capability gate can hide the row whole
    QPushButton* m_apfBtn{nullptr};
    QSlider*     m_apfSlider{nullptr};
    QLineEdit*   m_apfEdit{nullptr};
    // Permissive default, matching RadioModel::hasAudioPeakingFilter()'s
    // disconnected rule: the row shows until a backend says otherwise, so it
    // does not blink out of existence on every Flex disconnect edge.
    bool m_hasAudioPeakingFilter{true};

    // ── Shared state ─────────────────────────────────────────────────────

    bool m_transmitControlsAvailable{true};
    bool m_updatingFromModel{false};
    // ANAN-100D port: on a radio whose Flex jacks do not exist, the source
    // list offers PC / MIC (the radio's own mic jack, AppSettings
    // "AnanMicSource") and +ACC becomes "+20dB" (radio mic boost,
    // "AnanMicBoost").
    void applyRadioMicChoice();
    // Build 524: the mic level is kept apart for the computer's microphone
    // and the codec's ("AnanMicLevelPc" / "AnanMicLevelCdc"); the source the
    // slider shows the level of, -1 before the first look.
    int m_ananMicSrcShown{-1};
    // The radio's jacks are not Flex's: either the capability says inputs are
    // not selectable or the host modulates (HL2 / ANAN).
    [[nodiscard]] bool radioMicMode() const;
    bool m_radeActive{false};

    // Build 1074: the VOX rows (setVoxSettingsShown).
    QWidget* m_voxBox{nullptr};
    QPushButton* m_voxBtn{nullptr};
    QSlider* m_voxLevelSlider{nullptr};
    QLabel* m_voxLevelLabel{nullptr};
    QSlider* m_voxHangSlider{nullptr};
    QLabel* m_voxHangLabel{nullptr};
    QPushButton* m_antiVoxBtn{nullptr};
    QSlider* m_antiVoxSlider{nullptr};
    QLabel* m_antiVoxLabel{nullptr};

    // Client-side peak hold with slow decay for compression gauge
    float m_compHeld{0.0f};
    static constexpr float kCompDecayRate = 0.5f;
};

} // namespace AetherSDR
