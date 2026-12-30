// MainWindow_Controllers.cpp — external-controller methods of MainWindow:
// FlexControl, USB HID encoders (RC-28, TMate 2, Ulanzi Dial, PowerMate,
// Contour Shuttle), StreamDeck+ labels, MIDI parameter registry (HAVE_MIDI),
// and the control-devices support-bundle snapshot. Constructor wiring for these
// is in MainWindow.cpp.

#include "MainWindow.h"

#include "FlexControlDialog.h"
#include "MainWindowHelpers.h"
#include "core/backends/anan/AnanUiState.h"   // build 863: MIDI BIN
#include "MidiTxDispatch.h"
#include "MixerControlAvailability.h"
#include "VoiceModeGate.h"   // isCwMode() — one CW-mode list, not thirteen
#include "SpectrumOverlayMenu.h"
#include "core/AppSettings.h"
#include "core/CwTrace.h"
#include "core/DigitalVoiceFeature.h"
#include "core/KiwiSdrProtocol.h"
#include "core/LogManager.h"
#include "core/MidiSettings.h"
#include "core/UlanziDialBackend.h"
#include "core/UlanziDialMappings.h"
#include "AppletPanel.h"
#include "CwApplet.h"
#include "core/IambicKeyer.h"
#include "PanadapterApplet.h"
#include "PanadapterStack.h"
#include "RC28MappingDialog.h"
#include "RadioSetupDialog.h"
#include "UlanziDialMapperDialog.h"
#include "RxApplet.h"
#include "PsApplet.h"                              // build 883: MIDI PureSignal
#include "VfoWidget.h"                             // build 883: MIDI Zero Beat
#include "core/backends/anan/AnanPureSignal.h"     // build 883
#include "SpectrumWidget.h"
#include "PanadapterMessageOverlay.h"
#include "TitleBar.h"
#include "gui/RecallSnapshot.h"   // build 1226: MIDI Sub RX
#include "models/SliceModel.h"
#include "FirmwareInstallDialog.h"
#include "Ctr2AudioSpectrumFeeder.h"
#include "models/Ctr2ProxyModel.h"

#include <QDateTime>
#include <QHostAddress>

#include <QColor>
#include <QPainter>
#include <QThread>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include <algorithm>
#include <cmath>
#include <tuple>

namespace AetherSDR {

namespace {

// Capture on the emitting device thread, before the first queued GUI hop.
// No model/widget is read there; only the producer's atomic input fence is
// copied. The typed scope is constructed and consumed on the model thread.
template<class Sender, class... Args, class Handler>
void connectDeviceInput(Sender* sender, void (Sender::*signal)(Args...), QObject* receiver,
                        const std::shared_ptr<TxController>& source, Handler handler)
{
    QObject::connect(sender, signal, receiver, [receiver, source, handler](Args... args) {
        const TxCoordinator::Request input = source->captureRawInput();
        QMetaObject::invokeMethod(receiver, [source, handler, input, values = std::make_tuple(args...)] {
            const auto scope = TxController::captureInputScope(source, input);
            if (!scope || !scope->valid()) { return; }
            std::apply([&](const auto&... value) { handler(value..., scope); }, values);
        }, Qt::QueuedConnection);
    }, Qt::DirectConnection);
}

template<class Sender, class... Args>
void fenceDeviceDisconnect(Sender* sender, void (Sender::*signal)(bool, Args...), QObject* receiver,
                           const std::shared_ptr<TxController>& source)
{
    QObject::connect(sender, signal, receiver, [receiver, source](bool connected, Args...) {
        if (!connected) {
            source->discardDeviceInputs();
            QMetaObject::invokeMethod(receiver, [source] { source->cleanupDeviceInputs(); }, Qt::QueuedConnection);
        }
    }, Qt::DirectConnection);
}

constexpr int kTMate2DefaultOverlayDurationMs = 1500;

QString formatTMate2PowerSmallText(float watts)
{
    // std::lround(NaN) is unspecified; clamp to 0 first, mirroring powerBars().
    if (!std::isfinite(watts))
        watts = 0.0f;
    const int roundedWatts = std::clamp(static_cast<int>(std::lround(watts)), 0, 9999);
    if (roundedWatts <= 999)
        return QString::number(roundedWatts);

    const int tenthsKw = std::clamp(static_cast<int>(std::lround(watts / 100.0f)), 10, 99);
    return QStringLiteral("%1k%2").arg(tenthsKw / 10).arg(tenthsKw % 10);
}

bool usesExternalReceiveControls(const SliceModel* slice)
{
    return slice && slice->externalReceiveReplacementActive();
}

// #5384: the AGC-T knob is agc_off_level while AGC is off (0..100 on every
// backend) and agc_threshold otherwise; SliceModel's agcTKnob* members own
// that decision, the helpers below only keep the controller's 0..100 scale
// in step with it.
int agcThresholdMinimumForSlice(const SliceModel* slice)
{
    return slice ? slice->agcTKnobMinimum() : 0;
}

int agcThresholdMaximumForSlice(const SliceModel* slice)
{
    return slice ? slice->agcTKnobMaximum() : 100;
}

int controllerValueToAgcThreshold(const SliceModel* slice, float value)
{
    const float clamped = std::clamp(value, 0.0f, 100.0f);
    if (!usesExternalReceiveControls(slice) || slice->agcTKnobUsesOffLevel()) {
        // agc_off_level and a Flex agc_threshold are both 0..100: 1:1.
        return static_cast<int>(std::lround(clamped));
    }
    constexpr float kUiSpan = 100.0f;
    const float agcSpan =
        static_cast<float>(KiwiSdrProtocol::kAgcThresholdMaxDb
                           - KiwiSdrProtocol::kAgcThresholdMinDb);
    return KiwiSdrProtocol::kAgcThresholdMinDb
        + static_cast<int>(std::lround(clamped * agcSpan / kUiSpan));
}

float agcThresholdToControllerValue(const SliceModel* slice)
{
    if (!slice) {
        return 0.0f;
    }
    if (!usesExternalReceiveControls(slice) || slice->agcTKnobUsesOffLevel()) {
        return static_cast<float>(slice->agcTKnobLevel());
    }
    constexpr float kUiSpan = 100.0f;
    const float agcSpan =
        static_cast<float>(KiwiSdrProtocol::kAgcThresholdMaxDb
                           - KiwiSdrProtocol::kAgcThresholdMinDb);
    return std::clamp(
        static_cast<float>(slice->receiveAgcThreshold()
                           - KiwiSdrProtocol::kAgcThresholdMinDb)
            * kUiSpan / agcSpan,
        0.0f, kUiSpan);
}

int agcThresholdOverlayValue(const SliceModel* slice, int threshold)
{
    if (!usesExternalReceiveControls(slice) || slice->agcTKnobUsesOffLevel()) {
        return threshold;
    }
    return std::clamp(
        static_cast<int>(std::lround(
            static_cast<float>(threshold - KiwiSdrProtocol::kAgcThresholdMinDb)
                * 100.0f
                / static_cast<float>(KiwiSdrProtocol::kAgcThresholdMaxDb
                                     - KiwiSdrProtocol::kAgcThresholdMinDb))),
        0, 100);
}

QString tmate2EncoderDefaultAction(int encoderIndex)
{
    switch (encoderIndex) {
    case 0:  return QStringLiteral("WheelFrequency");
    case 1:  return QStringLiteral("WheelRit");
    case 2:  return QStringLiteral("WheelXit");
    default: return QStringLiteral("WheelFrequency");
    }
}

QString tmate2KeyDefaultAction(int keyIndex)
{
    switch (keyIndex) {
    case 0:  return QStringLiteral("ToggleMox");
    case 1:  return QStringLiteral("ToggleAgc");
    case 2:  return QStringLiteral("BandZoom");
    case 3:  return QStringLiteral("ToggleApf");
    case 4:  return QStringLiteral("ToggleMute");
    case 5:  return QStringLiteral("ToggleRit");
    default: return QStringLiteral("None");
    }
}

QString tmate2PushDefaultAction(int encoderIndex)
{
    switch (encoderIndex) {
    case 0:  return QStringLiteral("StepCycle");
    case 1:  return QStringLiteral("ToggleRit");
    case 2:  return QStringLiteral("ToggleXit");
    default: return QStringLiteral("None");
    }
}

// PC Audio as the title bar persists it -- the same read applyMasterVolume()
// makes to decide whether the master level is this computer's output.
static bool pcAudioEnabledSetting()
{
    return AppSettings::instance().value("PcAudioEnabled", "True").toString() == "True";
}

static bool isCwMomentaryActionId(const QString& id)
{
    return id == QLatin1String(kCwStraightKeyActionId)
        || id == QLatin1String(kCwLeftPaddleActionId)
        || id == QLatin1String(kCwRightPaddleActionId);
}


// FlexControl wheel/button action decoding — moved with their only
// callers from MainWindow.cpp's anonymous namespace (#3351 Phase 1a).
bool flexWheelModeForAction(const QString& actionName, FlexWheelMode& mode)
{
    if (actionName == QLatin1String("WheelFrequency")) {
        mode = FlexWheelMode::Frequency;
    } else if (actionName == QLatin1String("WheelVolume")) {
        mode = FlexWheelMode::Volume;
    } else if (actionName == QLatin1String("WheelPower")) {
        mode = FlexWheelMode::Power;
    } else if (actionName == QLatin1String("WheelRit")) {
        mode = FlexWheelMode::Rit;
    } else if (actionName == QLatin1String("WheelXit")) {
        mode = FlexWheelMode::Xit;
    } else if (actionName == QLatin1String("WheelMasterAf")) {
        // Back-compat for saved FlexControl bindings made before #2986
        // consolidation.  Routes to the same Volume mode (master volume).
        mode = FlexWheelMode::Volume;
    } else if (actionName == QLatin1String("WheelSliceAudio")) {
        mode = FlexWheelMode::SliceAudio;
    } else if (actionName == QLatin1String("WheelHeadphoneVolume")) {
        mode = FlexWheelMode::HeadphoneVolume;
    } else if (actionName == QLatin1String("WheelAgcT")) {
        mode = FlexWheelMode::AgcT;
    } else if (actionName == QLatin1String("WheelApf")) {
        mode = FlexWheelMode::Apf;
    } else if (actionName == QLatin1String("WheelCwSpeed")) {
        mode = FlexWheelMode::CwSpeed;
    } else {
        return false;
    }
    return true;
}

QString flexControlButtonAction(int button, int action)
{
    static const char* defaults[4][3] = {
        {"StepUp",     "StepDown",     "None"},
        {"ToggleMox",  "ToggleTune",   "None"},
        {"ToggleMute", "ToggleLock",   "None"},
        {"StepUp",     "StepDown",     "None"},
    };
    const char* fallback = (button >= 1 && button <= 4 && action >= 0 && action <= 2)
                               ? defaults[button - 1][action] : "None";
    return AppSettings::instance()
        .value(QString("FlexControlBtn%1Action%2").arg(button).arg(action), fallback)
        .toString();
}

} // namespace

void MainWindow::showFlexControlDialog()
{
    // No capability check: the knob is a host serial device (#5778).
    // A canon workspace window: created directly rather than through
    // showOrRaisePersistent(), which would apply View → Frameless Window.
    const bool wasFresh = !m_flexControlDialog;
    if (wasFresh) {
        auto* dialog = new FlexControlDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        m_flexControlDialog = dialog;
    }
    m_flexControlDialog->show();
    m_flexControlDialog->raise();
    m_flexControlDialog->activateWindow();
    if (wasFresh && m_flexControlDialog) {
        connect(m_flexControlDialog, &FlexControlDialog::virtualWheelSteps,
                this, &MainWindow::handleVirtualFlexControlWheel);
        connect(m_flexControlDialog, &FlexControlDialog::virtualButtonPressed,
                this, qOverload<int, int>(&MainWindow::handleFlexControlButton));
        connect(m_flexControlDialog, &FlexControlDialog::virtualButtonPressed,
                this, [this](int button, int action) {
            if (m_flexControlDialog)
                m_flexControlDialog->reflectButtonPress(button, action);
        });
        connect(m_flexControlDialog, &FlexControlDialog::flexControlSettingsChanged,
                this, [this] {
            if (m_radioSetupDialog)
                m_radioSetupDialog->refreshFlexControlButtonActions();
            syncFlexControlIndicatorForSettings();
#ifdef HAVE_SERIALPORT
            const bool invert = AppSettings::instance()
                .value("FlexControlInvertDir", "False").toString() == "True";
            QMetaObject::invokeMethod(m_flexControl, [this, invert] {
                m_flexControl->setInvertDirection(invert);
            });
#endif
        });
        connect(m_flexControlDialog, &FlexControlDialog::physicalDetectRequested,
                this, [this] {
#ifdef HAVE_SERIALPORT
            const QString port = FlexControlManager::detectPort();
            if (port.isEmpty()) {
                m_flexControlConnected = false;
                if (m_flexControlDialog)
                    m_flexControlDialog->setPhysicalReady(false);
                if (m_radioSetupDialog)
                    m_radioSetupDialog->setFlexControlConnectionStatus(false);
                return;
            }

            auto& settings = AppSettings::instance();
            settings.setValue("FlexControlPort", port);
            settings.setValue("FlexControlOpen", "True");
            settings.save();

            const bool invert = settings.value("FlexControlInvertDir", "False").toString() == "True";
            QMetaObject::invokeMethod(m_flexControl, [this, port, invert] {
                m_flexControl->setInvertDirection(invert);
                m_flexControl->open(port);
            });
#else
            if (m_flexControlDialog)
                m_flexControlDialog->setPhysicalReady(false);
#endif
        });
#ifdef HAVE_SERIALPORT
        connect(m_flexControlDialog, &FlexControlDialog::configureRequested,
                this, [this] {
            // Same deep-link pattern as Settings → USB Cables… (#4940), but
            // scrolled onto the FlexControl Tuning Knob group itself rather
            // than just landing on top of the page (PR #5157 review).
            if (RadioSetupDialog* dlg = openRadioSetupPage())
                dlg->revealFlexControlSettings();
        });
#endif
        connect(m_flexControlDialog, &FlexControlDialog::physicalDisconnectRequested,
                this, [this] {
#ifdef HAVE_SERIALPORT
            auto& settings = AppSettings::instance();
            settings.setValue("FlexControlOpen", "False");
            settings.save();
            m_flexControlConnected = false;
            if (m_flexControlDialog)
                m_flexControlDialog->setPhysicalReady(false);
            if (m_radioSetupDialog)
                m_radioSetupDialog->setFlexControlConnectionStatus(false);
            QMetaObject::invokeMethod(m_flexControl, [this] {
                // Unconditional: after a port drop the driver is closed but
                // still retrying, and only close() stops it wanting the port
                // back. close() is idempotent when already closed. (#4574)
                m_flexControl->close();
            });
#endif
        });
    }
    syncFlexControlDialog();
}

void MainWindow::syncFlexControlDialog()
{
    if (!m_flexControlDialog)
        return;

    auto* s = activeSlice();
    m_flexControlDialog->setSlice(s);
#ifdef HAVE_SERIALPORT
    m_flexControlDialog->setPhysicalReady(
        m_flexControlConnected,
        m_flexControlConnected && m_flexControl ? m_flexControl->portName() : QString());
#else
    m_flexControlDialog->setPhysicalReady(false);
#endif
    int stepHz = 100;
    if (auto* sw = spectrumForSlice(s))
        stepHz = sw->stepSize();
    else if (s && s->stepHz() > 0)
        stepHz = s->stepHz();
    m_flexControlDialog->setStepSize(stepHz);
    m_flexControlDialog->setActiveAuxButton(m_flexActiveLedButton);
}

bool MainWindow::ulanziDialEnabled() const
{
    return UlanziDialMappings::enabled();
}

void MainWindow::applyUlanziDialEnabled()
{
    if (!m_dialBackend) {
        return;
    }
    const bool enabled = ulanziDialEnabled();
    // Say so once per state change: with the dial off, the backend never
    // scans, and nothing else in the log would explain a dial that is ignored.
    if (enabled != m_ulanziDialEnabledLogged) {
        m_ulanziDialEnabledLogged = enabled;
        if (enabled) {
            qCInfo(lcDevices) << "Ulanzi Dial: on; a connected dial is used when detected";
        } else {
            qCInfo(lcDevices) << "Ulanzi Dial: turned off in Radio Setup → Serial &"
                              << "Controllers; a connected dial is left to the OS";
        }
    }
    QMetaObject::invokeMethod(m_dialBackend,
                              enabled ? &UlanziDialBackend::start
                                      : &UlanziDialBackend::stop,
                              Qt::QueuedConnection);
    // Queued behind start()/stop() on the same thread, so the dialog's reply
    // describes the backend after the change.
    if (m_ulanziMapperDialog) {
        m_ulanziMapperDialog->refreshStatus();
    }
}

void MainWindow::syncFlexControlIndicatorForSettings()
{
    if (m_flexActiveLedButton < 1 || m_flexActiveLedButton > 3) {
        syncFlexControlDialog();
        return;
    }

    FlexWheelMode mode = FlexWheelMode::Frequency;
    if (flexWheelModeForAction(flexControlButtonAction(m_flexActiveLedButton, 0), mode)) {
        m_flexWheelMode = mode;
        setFlexControlHardwareIndicator(m_flexActiveLedButton);
    } else {
        m_flexWheelMode = FlexWheelMode::Frequency;
        setFlexControlHardwareIndicator(0);
    }
    syncFlexControlDialog();
}

void MainWindow::setFlexControlHardwareIndicator(int button)
{
    if (button < 1 || button > 3) {
        button = 0;
    }
    m_flexActiveLedButton = button;
#ifdef HAVE_SERIALPORT
    if (m_flexControl) {
        QMetaObject::invokeMethod(m_flexControl, [this, button] {
            m_flexControl->setActiveLedButton(button);
        });
    }
#else
    Q_UNUSED(button);
#endif
}

void MainWindow::handleFlexControlTuneSteps(int steps)
{
    switch (m_flexWheelMode) {
    case FlexWheelMode::Frequency:
        applyFlexControlWheelAction(QStringLiteral("WheelFrequency"), steps);
        break;
    case FlexWheelMode::Volume:
        applyFlexControlWheelAction(QStringLiteral("WheelVolume"), steps);
        break;
    case FlexWheelMode::Power:
        applyFlexControlWheelAction(QStringLiteral("WheelPower"), steps);
        break;
    case FlexWheelMode::Rit:
        applyFlexControlWheelAction(QStringLiteral("WheelRit"), steps);
        break;
    case FlexWheelMode::Xit:
        applyFlexControlWheelAction(QStringLiteral("WheelXit"), steps);
        break;
    case FlexWheelMode::SliceAudio:
        applyFlexControlWheelAction(QStringLiteral("WheelSliceAudio"), steps);
        break;
    case FlexWheelMode::HeadphoneVolume:
        applyFlexControlWheelAction(QStringLiteral("WheelHeadphoneVolume"), steps);
        break;
    case FlexWheelMode::AgcT:
        applyFlexControlWheelAction(QStringLiteral("WheelAgcT"), steps);
        break;
    case FlexWheelMode::Apf:
        applyFlexControlWheelAction(QStringLiteral("WheelApf"), steps);
        break;
    case FlexWheelMode::CwSpeed:
        applyFlexControlWheelAction(QStringLiteral("WheelCwSpeed"), steps);
        break;
    }
}

void MainWindow::handleFlexControlButton(int button, int action)
{
    handleFlexControlButton(button, action, TxController::captureInputScope(m_radioModel.localTxController()));
}

void MainWindow::handleFlexControlButton(int button, int action,
                                        const std::shared_ptr<TxController>& controller)
{
    // Knob press while a wheel function is active returns to frequency mode (#1354).
    if (button == 4 && action == 0 && m_flexWheelMode != FlexWheelMode::Frequency) {
        m_flexWheelMode = FlexWheelMode::Frequency;
        setFlexControlHardwareIndicator(0);
        syncFlexControlDialog();
        return;
    }

    const QString actionName = flexControlButtonAction(button, action);
    FlexWheelMode requestedWheelMode = FlexWheelMode::Frequency;
    const bool actionControlsWheel = flexWheelModeForAction(actionName, requestedWheelMode);
    if (button >= 1 && button <= 3 && action == 0 && !actionControlsWheel) {
        m_flexWheelMode = FlexWheelMode::Frequency;
        setFlexControlHardwareIndicator(0);
    }

    if (actionName == "StepUp") {
        if (auto* rx = m_appletPanel->rxApplet()) rx->cycleStepUp();
    } else if (actionName == "StepDown") {
        if (auto* rx = m_appletPanel->rxApplet()) rx->cycleStepDown();
    } else if (actionName == "ToggleMox") {
        if (!controller || !controller->valid()) { return; }
        const auto input = controller->capture(TxController::Activity::Mox);
        if (m_radioModel.transmitModel().isTransmitting()) { input.stop(); }
        else { (void)input.start(); }
    } else if (actionName == "ToggleTune") {
        if (!controller || !controller->valid()) { return; }
        const auto input = controller->capture(TxController::Activity::Tune);
        if (m_radioModel.transmitModel().isTuning()) { input.stop(); }
        else { (void)input.start(); }
    } else if (actionName == "ToggleMute") {
        if (m_audio) m_audio->setMuted(!m_audio->isMuted());
    } else if (actionName == "ToggleLock") {
        if (auto* s = activeSlice()) s->setLocked(!s->isLocked());
    } else if (actionName == "ClearRit") {
        if (auto* s = activeSlice()) s->setRit(s->ritOn(), 0);
    } else if (actionName == "ClearXit") {
        if (auto* s = activeSlice()) s->setXit(s->xitOn(), 0);
    } else if (actionName == "ToggleApf") {
        if (auto* s = activeSlice()) s->setApf(!s->apfOn());
    } else if (actionName == "BandZoom") {
        // Radio-authoritative per-pan toggle shared by all entry points (#4057).
        togglePanZoomMode(/*segmentZoom=*/false);
    } else if (actionName == "SegmentZoom") {
        togglePanZoomMode(/*segmentZoom=*/true);
    } else if (actionName == "NextSlice") {
        const auto& slices = m_radioModel.slices();
        if (slices.size() > 1) {
            int idx = 0;
            for (int i = 0; i < slices.size(); ++i) {
                if (slices[i]->sliceId() == m_activeSliceId) { idx = i; break; }
            }
            setActiveSlice(slices[(idx + 1) % slices.size()]->sliceId());
        }
    } else if (actionName == "PrevSlice") {
        const auto& slices = m_radioModel.slices();
        if (slices.size() > 1) {
            int idx = 0;
            for (int i = 0; i < slices.size(); ++i) {
                if (slices[i]->sliceId() == m_activeSliceId) { idx = i; break; }
            }
            setActiveSlice(slices[(idx - 1 + slices.size()) % slices.size()]->sliceId());
        }
    } else if (actionName == "ToggleAgc") {
        if (auto* s = activeSlice()) {
            static const char* modes[] = {"off", "slow", "med", "fast"};
            const QString cur = s->receiveAgcMode().toLower();
            int idx = 0;
            for (int i = 0; i < 4; ++i) {
                if (cur == modes[i]) { idx = i; break; }
            }
            s->setAgcMode(modes[(idx + 1) % 4]);
        }
    } else if (actionName == "VolumeUp") {
        // Route to master volume to match SmartSDR behavior (#2921).
        const int current = m_radioModel.activeOutputVolumePercent();
        const int next = std::clamp(current + 5, 0, 100);
        if (m_titleBar)
            m_titleBar->setMasterVolume(next);
        applyMasterVolume(next);
    } else if (actionName == "VolumeDown") {
        const int current = m_radioModel.activeOutputVolumePercent();
        const int next = std::clamp(current - 5, 0, 100);
        if (m_titleBar)
            m_titleBar->setMasterVolume(next);
        applyMasterVolume(next);
    } else if (actionControlsWheel) {
        m_flexWheelMode = requestedWheelMode;
        setFlexControlHardwareIndicator(button);
    } else if (actionName == "SplitMonitorTx") {
        // Monitor TX — hear where you are about to transmit. The controller
        // layer delivers presses only, with no release edge, so this TOGGLES
        // where the keyboard's "Monitor TX (Hold)" holds. Both drive the same
        // begin/end pair, so the two can be mixed without getting out of step.
        if (m_splitMonitor.active()) endSplitMonitor();
        else                      beginSplitMonitor();
    } else if (actionName == "SplitActiveSlice") {
        if (!m_splitActive) {
            if (SliceModel* source = activeSlice()) { enterSplit(source->sliceId()); }
        } else {
            disableSplit();
        }
    } else if (actionName.startsWith("CwxF")) {
        // Same gate the panel's own F1-F12 shortcuts carry: a radio with no CWX
        // text buffer never gains one, and a mapped hardware button that emits
        // `cwx send` into a backend with no such verb is the "silently does
        // nothing" report, not a working control. The action stays assignable —
        // the binding is operator-scoped and outlives any one radio.
        if (!m_radioModel.hasRadioSideCwKeyer()
            || !m_radioModel.hasCwTextStoredMacros()) {
            qCDebug(lcCw) << "CWX macro action" << actionName
                          << "ignored: radio has no stored text-keyer macros";
            showUnsupportedControlNotice();
        } else {
            bool ok = false;
            const int idx = actionName.mid(4).toInt(&ok);
            if (ok && idx >= 1 && idx <= 12)
                m_radioModel.cwxModel().sendMacro(idx);
        }
    }

    syncFlexControlDialog();
}

void MainWindow::handleVirtualFlexControlWheel(const QString& actionId, int steps)
{
    applyFlexControlWheelAction(actionId, steps);
}

#ifdef HAVE_HIDAPI
// Contour shuttle ring (#5928)

void MainWindow::onShuttleChanged(int position)
{
    if (position == 0) {
        stopShuttle();
        return;
    }
    const bool starting = (m_shuttleRate.position() == 0);
    m_shuttleRate.setPosition(position);
    if (!starting)
        return;

    // Read the settings once per deflection rather than on every tick.
    m_shuttleAction =
        HidEncoderManager::shuttleMappingField("action", QStringLiteral("WheelFrequency"));
    const QString speed =
        HidEncoderManager::shuttleMappingField("speed", QStringLiteral("Normal"));
    m_shuttleSpeed = speed == QLatin1String("Slow") ? 0.5
                   : speed == QLatin1String("Fast") ? 2.0 : 1.0;
    m_shuttleLockNotified = false;
    m_shuttleClock.start();
    m_shuttleTimer->start();
}

void MainWindow::stopShuttle()
{
    if (m_shuttleTimer)
        m_shuttleTimer->stop();
    m_shuttleRate.reset();
    m_shuttleLockNotified = false;
}

void MainWindow::onShuttleTick()
{
    // Real elapsed time, so a late tick does not slow the sweep; capped so a
    // stalled event loop cannot turn into one huge jump.
    const double dt = std::min(m_shuttleClock.restart() / 1000.0, 0.2);

    auto* s = activeSlice();
    if (!s)
        return;

    int unitHz = 0;
    double maxRateHz = 0.0;
    if (m_shuttleAction == QLatin1String("WheelFrequency")) {
        if (s->isLocked()) {
            // Once per deflection: notifyTuneBlockedByLock() also cancels
            // direct frequency entry, so repeating it every tick would stop
            // the operator typing a frequency while the ring is held.
            if (!m_shuttleLockNotified) {
                s->notifyTuneBlockedByLock();
                m_shuttleLockNotified = true;
            }
            m_flexTargetMhz = -1.0;
            m_shuttleRate.resetRemainder();
            return;
        }
        auto* sw = spectrumForSlice(s);
        unitHz = sw ? sw->stepSize() : (s->stepHz() > 0 ? s->stepHz() : 100);
        maxRateHz = 200'000.0;
    } else if (m_shuttleAction == QLatin1String("WheelRit")
               || m_shuttleAction == QLatin1String("WheelXit")) {
        // applyFlexControlWheelAction moves RIT/XIT 10 Hz per step, within
        // +/-9999 Hz: keep the top speed low enough to stay controllable.
        unitHz = 10;
        maxRateHz = 1'000.0;
    } else {
        return;  // None, or an unknown value
    }

    const int steps = m_shuttleRate.tick(dt, unitHz, m_shuttleSpeed, maxRateHz);
    if (steps == 0) {
        return;
    }
    // A held ring must not resend an unchanged offset on every timer tick.
    if (m_shuttleAction == QLatin1String("WheelRit") && s->ritOn()
        && std::clamp(s->ritFreq() + steps * 10, -9999, 9999) == s->ritFreq()) {
        return;
    }
    if (m_shuttleAction == QLatin1String("WheelXit") && s->xitOn()
        && std::clamp(s->xitFreq() + steps * 10, -9999, 9999) == s->xitFreq()) {
        return;
    }
    applyFlexControlWheelAction(m_shuttleAction, steps);
}

// static
QString MainWindow::hidEncoderDefaultAction(int encoderIndex)
{
    switch (encoderIndex) {
    case 0:  return QStringLiteral("WheelFrequency");
    case 1:  return QStringLiteral("WheelRit");
    case 2:  return QStringLiteral("WheelXit");
    case 3:  return QStringLiteral("WheelVolume");
    default: return QStringLiteral("WheelFrequency");
    }
}

// static
QString MainWindow::hidEncoderDefaultPushAction(int encoderIndex)
{
    switch (encoderIndex) {
    case 0:  return QStringLiteral("StepCycle");  // tuning encoder push → cycle step size
    case 1:  return QStringLiteral("ToggleRit");
    case 2:  return QStringLiteral("ToggleXit");
    case 3:  return QStringLiteral("None");
    default: return QStringLiteral("None");
    }
}

// True when the hold action assigned to an RC-28 F-key is currently engaged, so
// that key's LED should be lit. Lets any toggleable hold action (mute, RIT, XIT,
// slice lock, fast/fine tune) drive its own button's LED — not just the tune
// modes. Returns false for non-stateful actions, which simply leave the LED off.
bool MainWindow::rc28HoldActionActive(const QString& action) const
{
    if (action == "TuneFast")   return m_hidFastTune;
    if (action == "FineTune")   return m_hidFineTune;
    if (action == "ToggleMute") return m_audio && m_audio->isMuted();
    if (auto* s = activeSlice()) {
        if (action == "ToggleRit")  return s->ritOn();
        if (action == "ToggleXit")  return s->xitOn();
        if (action == "ToggleLock") return s->isLocked();
    }
    return false;
}

// Compute the current RC-28 LED byte from radio + RC-28 action state and send
// it to the device on its ExtControllers thread. (#3323)
// Active-low: bit0=TX, bit1=F1, bit2=F2, bit3=LINK. 0=LED on, 1=LED off.
void MainWindow::updateRC28Leds()
{
    if (!m_hidEncoder || !m_hidEncoder->isOpen() || !m_hidEncoder->isRC28Compatible()) return;
    uint8_t b = HidEncoderManager::RC28_LEDS_OFF;  // 0x0F — start all off
    b &= ~0x08u;  // LINK always on while connected
    if (m_radioModel.transmitModel().isTransmitting()) b &= ~0x01u;  // TX
    // Each F-key's LED reflects the on/off state of the hold action assigned to
    // that key: F1 → bit1, F2 → bit2. (FlexRC-28 maps functions to LEDs the same
    // way and drives bit2 freely, confirming there is no per-button lock.)
    const QString f1Hold = HidEncoderManager::rc28MappingField("f1Hold", "TuneFast");
    const QString f2Hold = HidEncoderManager::rc28MappingField("f2Hold", "ModeCycle");
    if (rc28HoldActionActive(f1Hold)) b &= ~0x02u;  // F1 LED
    if (rc28HoldActionActive(f2Hold)) b &= ~0x04u;  // F2 LED
    if (b == m_lastRC28LedByte) return;  // skip USB write when byte unchanged (#3313)
    m_lastRC28LedByte = b;
    QMetaObject::invokeMethod(m_hidEncoder, [this, ledByte = b] {
        m_hidEncoder->setRC28Leds(ledByte);
    });
}

bool MainWindow::tmate2OverlayActive() const
{
    return m_tmate2Overlay != TMate2Overlay::None
        && QDateTime::currentMSecsSinceEpoch() <= m_tmate2OverlayUntilMs;
}

QString MainWindow::tmate2OverlayName() const
{
    switch (m_tmate2Overlay) {
    case TMate2Overlay::Volume: return QStringLiteral("volume");
    case TMate2Overlay::Power:  return QStringLiteral("power");
    case TMate2Overlay::Speed:  return QStringLiteral("speed");
    case TMate2Overlay::Wpm:    return QStringLiteral("wpm");
    case TMate2Overlay::Rit:    return QStringLiteral("rit");
    case TMate2Overlay::Xit:    return QStringLiteral("xit");
    case TMate2Overlay::Shift:  return QStringLiteral("shift");
    case TMate2Overlay::Agc:    return QStringLiteral("agc");
    case TMate2Overlay::Apf:    return QStringLiteral("apf");
    case TMate2Overlay::Text:   return QStringLiteral("text");
    case TMate2Overlay::None:   break;
    }
    return QString();
}

int MainWindow::tmate2IdleTimeoutMs() const
{
    auto& settings = AppSettings::instance();
    const QVariant raw = settings.value("TMate2UserInteractionTimeoutMs");
    if (!raw.isValid())
        return 0;
    const int timeoutMs = raw.toInt();
    if (timeoutMs <= 0)
        return 0;
    return std::clamp(timeoutMs, 100, 60000);
}

void MainWindow::restartTMate2IdleTimer()
{
    if (!m_hidEncoder || !m_hidEncoder->isOpen() || !m_hidEncoder->isTMate2()) return;
    const int idleMs = tmate2IdleTimeoutMs();
    if (idleMs <= 0) {
        m_tmate2IdleTimer.stop();
        return;
    }
    m_tmate2IdleTimer.start(idleMs);
}

void MainWindow::noteTMate2Interaction()
{
    if (!m_hidEncoder || !m_hidEncoder->isOpen() || !m_hidEncoder->isTMate2()) return;
    m_tmate2LastUserInteractionMs = QDateTime::currentMSecsSinceEpoch();
    if (m_tmate2DisplayBlanked) {
        m_tmate2DisplayBlanked = false;
        updateTMate2Display();
        updateTMate2Indicators();
    }
    restartTMate2IdleTimer();
}

void MainWindow::blankTMate2Display()
{
    if (!m_hidEncoder || !m_hidEncoder->isOpen() || !m_hidEncoder->isTMate2()) return;
    if (tmate2OverlayActive()) {
        restartTMate2IdleTimer();
        return;
    }
    const int idleMs = tmate2IdleTimeoutMs();
    if (idleMs <= 0)
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_tmate2LastUserInteractionMs > 0 &&
        now - m_tmate2LastUserInteractionMs < idleMs) {
        m_tmate2IdleTimer.start(static_cast<int>(idleMs - (now - m_tmate2LastUserInteractionMs)));
        return;
    }
    m_tmate2DisplayBlanked = true;
    QMetaObject::invokeMethod(m_hidEncoder, [this] {
        m_hidEncoder->setTMate2Display(0, 0);
        m_hidEncoder->clearTMate2Indicators();
    });
}

void MainWindow::triggerTMate2Overlay(TMate2Overlay overlay, int value)
{
    if (!m_hidEncoder || !m_hidEncoder->isOpen() || !m_hidEncoder->isTMate2()) return;
    auto& settings = AppSettings::instance();
    const int durationMs = std::clamp(
        settings.value("TMate2OverlayDurationMs",
                       QString::number(kTMate2DefaultOverlayDurationMs)).toInt(),
        100, 10000);
    m_tmate2Overlay = overlay;
    m_tmate2OverlayValue = value;
    m_tmate2OverlayText.clear();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    m_tmate2LastUserInteractionMs = now;
    m_tmate2DisplayBlanked = false;
    m_tmate2OverlayUntilMs = now + durationMs;
    m_tmate2OverlayTimer.start(durationMs);
    updateTMate2Display();
    updateTMate2Indicators();
    restartTMate2IdleTimer();
}

void MainWindow::triggerTMate2TextOverlay(const QString& text)
{
    if (!m_hidEncoder || !m_hidEncoder->isOpen() || !m_hidEncoder->isTMate2()) return;
    auto& settings = AppSettings::instance();
    const int durationMs = std::clamp(
        settings.value("TMate2OverlayDurationMs",
                       QString::number(kTMate2DefaultOverlayDurationMs)).toInt(),
        100, 10000);
    m_tmate2Overlay = TMate2Overlay::Text;
    m_tmate2OverlayValue = 0;
    m_tmate2OverlayText = text;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    m_tmate2LastUserInteractionMs = now;
    m_tmate2DisplayBlanked = false;
    m_tmate2OverlayUntilMs = now + durationMs;
    m_tmate2OverlayTimer.start(durationMs);
    updateTMate2Display();
    updateTMate2Indicators();
    restartTMate2IdleTimer();
}

// Push frequency and S-meter/power to the TMate 2 LCD. small_val: RX is a
// linear dB offset from S9 (-73 dBm → 90, ±1 per dB, so S9+10 → 100, S5 → 66),
// clamped 0-999; TX is forward watts from the last txMetersChanged sample.
void MainWindow::updateTMate2Display()
{
    if (!m_hidEncoder || !m_hidEncoder->isOpen() || !m_hidEncoder->isTMate2()) return;
    if (m_tmate2DisplayBlanked) return;

    if (tmate2OverlayActive()) {
        const int32_t mainVal = m_tmate2OverlayValue;
        QString overlayText;
        auto fixed3 = [](int value) {
            return QStringLiteral("%1").arg(std::clamp(value, 0, 999), 3, 10,
                                            QLatin1Char('0'));
        };
        switch (m_tmate2Overlay) {
        case TMate2Overlay::Text:
            overlayText = m_tmate2OverlayText;
            break;
        case TMate2Overlay::Volume:
            overlayText = QStringLiteral("VOL %1").arg(fixed3(mainVal));
            break;
        case TMate2Overlay::Power:
            overlayText = QStringLiteral("PWR %1").arg(fixed3(mainVal));
            break;
        case TMate2Overlay::Agc:
            overlayText = QStringLiteral("AGC %1").arg(fixed3(mainVal));
            break;
        case TMate2Overlay::Apf:
            overlayText = QStringLiteral("APF %1").arg(fixed3(mainVal));
            break;
        case TMate2Overlay::Wpm:
            overlayText = QStringLiteral("WPM %1").arg(fixed3(mainVal));
            break;
        case TMate2Overlay::Rit:
            overlayText = QStringLiteral("RIT %1")
                .arg(mainVal, 5, 10, QLatin1Char(' '));
            break;
        case TMate2Overlay::Xit:
            overlayText = QStringLiteral("XIT %1")
                .arg(mainVal, 5, 10, QLatin1Char(' '));
            break;
        case TMate2Overlay::Speed:
            // Tuning step in Hz. Max preset step is 10 kHz, so use the short
            // "STP" label: "STP 10000" is exactly 9 chars and fits the main
            // display ("STEP 10000" would be 10 and truncate to "STEP 1000").
            overlayText = QStringLiteral("STP %1")
                .arg(mainVal, 5, 10, QLatin1Char(' '));
            break;
        case TMate2Overlay::Shift:
            // Groundwork: not yet triggered (no dispatcher raises Shift). Own
            // label so it never inherits the STEP readout if it is wired later.
            overlayText = QStringLiteral("SHFT %1")
                .arg(mainVal, 4, 10, QLatin1Char(' '));
            break;
        case TMate2Overlay::None:
            overlayText.clear();
            break;
        }
        QMetaObject::invokeMethod(m_hidEncoder, [this, overlayText] {
            m_hidEncoder->setTMate2OverlayDisplay(overlayText);
        });
        return;
    }
    if (m_tmate2Overlay != TMate2Overlay::None) {
        m_tmate2Overlay = TMate2Overlay::None;
        m_tmate2OverlayUntilMs = 0;
        m_tmate2OverlayText.clear();
    }

    // Frequency: active slice in Hz, 0 if no slice.
    uint32_t freqHz = 0;
    if (auto* s = activeSlice())
        freqHz = static_cast<uint32_t>(std::round(s->frequency() * 1e6));

    // S-meter small display: show the actual signal strength in dBm so the
    // number matches the AetherSDR UI reading.  The DBM and "-" indicator
    // segments (lit in setTMate2Indicators during RX) label it, so e.g.
    // -95 dBm reads as "-95".  The S-unit itself is conveyed by the 15-bar
    // bargraph, so the numeric and the bargraph are complementary, not
    // redundant.
    const int dbm       = static_cast<int>(std::round(m_tmate2SmeterDbm));
    const uint32_t sVal = static_cast<uint32_t>(std::clamp(std::abs(dbm), 0, 999));

    if (m_radioModel.transmitModel().isTransmitting()) {
        const QString powerText = formatTMate2PowerSmallText(m_tmate2TxWatts);
        QMetaObject::invokeMethod(m_hidEncoder, [this, freqHz, powerText] {
            m_hidEncoder->setTMate2DisplayText(freqHz, powerText);
        });
        return;
    }

    QMetaObject::invokeMethod(m_hidEncoder, [this, freqHz, sVal] {
        m_hidEncoder->setTMate2Display(freqHz, sVal);
    });
}

// Push the LED status byte to the TMate 2.
//   bit0 = radio connected; bit1 = VFO locked (active slice).
void MainWindow::updateTMate2Status()
{
    if (!m_hidEncoder || !m_hidEncoder->isOpen() || !m_hidEncoder->isTMate2()) return;
    uint8_t led = 0;
    if (m_radioModel.isConnected())                              led |= 0x01u;
    if (auto* s = activeSlice(); s && s->isLocked())            led |= 0x02u;
    QMetaObject::invokeMethod(m_hidEncoder, [this, led] {
        m_hidEncoder->setTMate2Status(led);
    });
}

// Push all indicator segments (RX/TX, mode, S-meter bargraph, RIT/XIT) to
// the TMate 2.  Called whenever any of these state items changes.
void MainWindow::updateTMate2Indicators()
{
    if (!m_hidEncoder || !m_hidEncoder->isOpen() || !m_hidEncoder->isTMate2()) return;
    if (m_tmate2DisplayBlanked) return;
    auto* s = activeSlice();
    const bool tx     = m_radioModel.transmitModel().isTransmitting();
    const QString mode = s ? s->mode() : QStringLiteral("USB");
    const bool rit    = s && s->ritOn();
    const bool xit    = s && s->xitOn();
    const float dbm   = m_tmate2SmeterDbm;
    const float txPowerWatts = m_tmate2TxWatts;
    const float txPowerFullScaleWatts =
        (m_radioModel.amplifier().present() && m_radioModel.amplifier().operate()) ? 2000.0f : 100.0f;
    auto& settings = AppSettings::instance();
    // TMate 2 settings list the main tuning encoder first, then the two
    // auxiliary encoders. The LCD labels those auxiliaries in the opposite
    // physical order: settings Encoder 3 is printed E1, Encoder 2 is printed E2.
    const QString lcdE1Action = settings.value(
        QStringLiteral("TMate2EncoderAction2"), QStringLiteral("WheelXit")).toString();
    const QString lcdE2Action = settings.value(
        QStringLiteral("TMate2EncoderAction1"), QStringLiteral("WheelRit")).toString();
    const uint8_t r = static_cast<uint8_t>(settings.value(
        tx ? "TMate2TxBacklightR" : "TMate2BacklightR",
        tx ? "255" : "0").toInt());
    const uint8_t g = static_cast<uint8_t>(settings.value(
        tx ? "TMate2TxBacklightG" : "TMate2BacklightG",
        tx ? "30" : "50").toInt());
    const uint8_t b = static_cast<uint8_t>(settings.value(
        tx ? "TMate2TxBacklightB" : "TMate2BacklightB",
        tx ? "0" : "255").toInt());
    if (tmate2OverlayActive()) {
        const QString overlay = tmate2OverlayName();
        const int overlayValue = m_tmate2OverlayValue;
        QMetaObject::invokeMethod(m_hidEncoder, [this, r, g, b, overlay, overlayValue, mode] {
            m_hidEncoder->setTMate2Backlight(r, g, b);
            m_hidEncoder->setTMate2OverlayIndicators(overlay, overlayValue, mode);
        });
        return;
    }
    QMetaObject::invokeMethod(m_hidEncoder,
        [this, tx, mode, dbm, rit, xit, r, g, b, lcdE1Action, lcdE2Action,
         txPowerWatts, txPowerFullScaleWatts] {
        m_hidEncoder->setTMate2Backlight(r, g, b);
        m_hidEncoder->setTMate2Indicators(tx, mode, dbm, rit, xit,
                                          lcdE1Action, lcdE2Action,
                                          txPowerWatts, txPowerFullScaleWatts);
    });
}

// Dispatch a resolved HID action name and optionally log it to the mapping
// dialog if it is open. Called for both F1/F2 hold (from the timer) and
// short-press (on release). (#3323)
void MainWindow::dispatchHidAction(const QString& actionName,
                                   const QString& gestureLabel,
                                   const std::shared_ptr<TxController>& controller)
{
    if (m_rc28MappingDialog && m_hidEncoder->isRC28Compatible())
        m_rc28MappingDialog->appendButtonEvent(gestureLabel, actionName);

    if (actionName == "StepCycle" || actionName == "StepUp") {
        if (auto* rx = m_appletPanel->rxApplet()) rx->cycleStepUp();
        if (auto* s = activeSlice()) {
            if (auto* sw = spectrumForSlice(s))
                triggerTMate2Overlay(TMate2Overlay::Speed, sw->stepSize());
        }
    } else if (actionName == "StepDown") {
        if (auto* rx = m_appletPanel->rxApplet()) rx->cycleStepDown();
        if (auto* s = activeSlice()) {
            if (auto* sw = spectrumForSlice(s))
                triggerTMate2Overlay(TMate2Overlay::Speed, sw->stepSize());
        }
    } else if (actionName == "ToggleRit") {
        if (auto* s = activeSlice()) {
            s->setRit(!s->ritOn(), s->ritFreq());
            triggerTMate2Overlay(TMate2Overlay::Rit, s->ritOn() ? s->ritFreq() : 0);
        }
    } else if (actionName == "ToggleXit") {
        if (auto* s = activeSlice()) s->setXit(!s->xitOn(), s->xitFreq());
    } else if (actionName == "ClearRit") {
        if (auto* s = activeSlice()) {
            s->setRit(s->ritOn(), 0);
            triggerTMate2Overlay(TMate2Overlay::Rit, 0);
        }
    } else if (actionName == "ClearXit") {
        if (auto* s = activeSlice()) s->setXit(s->xitOn(), 0);
    } else if (actionName == "ToggleMox") {
        if (!controller || !controller->valid()) { return; }
        const bool next = !m_radioModel.transmitModel().isTransmitting();
        const auto input = controller->capture(TxController::Activity::Mox);
        if (next) { (void)input.start(); } else { input.stop(); }
    } else if (actionName == "ToggleTune") {
        if (!controller || !controller->valid()) { return; }
        const bool next = !m_radioModel.transmitModel().isTuning();
        const auto input = controller->capture(TxController::Activity::Tune);
        if (next) { (void)input.start(); } else { input.stop(); }
#ifdef HAVE_HIDAPI
        triggerTMate2TextOverlay(next ? QStringLiteral("TUNE ON")
                                      : QStringLiteral("TUNE OFF"));
#endif
    } else if (actionName == "ToggleMute") {
        if (m_audio) {
            const bool next = !m_audio->isMuted();
            m_audio->setMuted(next);
#ifdef HAVE_HIDAPI
            triggerTMate2TextOverlay(next ? QStringLiteral("MUTE ON")
                                          : QStringLiteral("MUTE OFF"));
#endif
        }
    } else if (actionName == "ToggleLock") {
        if (auto* s = activeSlice()) {
            const bool next = !s->isLocked();
            s->setLocked(next);
#ifdef HAVE_HIDAPI
            updateTMate2Status();
            triggerTMate2TextOverlay(next ? QStringLiteral("LOCK ON")
                                          : QStringLiteral("LOCK OFF"));
#endif
        }
    } else if (actionName == "ToggleApf") {
        if (auto* s = activeSlice()) {
            const bool next = !s->apfOn();
            s->setApf(next);
#ifdef HAVE_HIDAPI
            triggerTMate2TextOverlay(next ? QStringLiteral("APF ON")
                                          : QStringLiteral("APF OFF"));
#endif
        }
    } else if (actionName == "ToggleAgc") {
        if (auto* s = activeSlice()) {
            static const char* modes[] = {"off","slow","med","fast"};
            const QString cur = s->receiveAgcMode().toLower();
            int idx = 0;
            for (int i = 0; i < 4; ++i) if (cur == modes[i]) { idx = i; break; }
            const int nextIdx = (idx + 1) % 4;
            s->setAgcMode(modes[nextIdx]);
#ifdef HAVE_HIDAPI
            static const char* labels[] = {"AGC OFF", "AGC SLO", "AGC MED", "AGC FST"};
            triggerTMate2TextOverlay(QString::fromLatin1(labels[nextIdx]));
#endif
        }
    } else if (actionName == "BandZoom") {
        // Radio-authoritative per-pan toggle shared by all entry points (#4057).
        togglePanZoomMode(/*segmentZoom=*/false);
    } else if (actionName == "SegmentZoom") {
        togglePanZoomMode(/*segmentZoom=*/true);
    } else if (actionName == "NextSlice") {
        const auto& slices = m_radioModel.slices();
        if (slices.size() > 1) {
            int idx = 0;
            for (int i = 0; i < slices.size(); ++i)
                if (slices[i]->sliceId() == m_activeSliceId) { idx = i; break; }
            setActiveSlice(slices[(idx + 1) % slices.size()]->sliceId());
        }
    } else if (actionName == "PrevSlice") {
        const auto& slices = m_radioModel.slices();
        if (slices.size() > 1) {
            int idx = 0;
            for (int i = 0; i < slices.size(); ++i)
                if (slices[i]->sliceId() == m_activeSliceId) { idx = i; break; }
            setActiveSlice(slices[(idx - 1 + slices.size()) % slices.size()]->sliceId());
        }
    } else if (actionName == "VolumeUp") {
        const int next = std::clamp(
            m_radioModel.activeOutputVolumePercent() + 5, 0, 100);
        if (m_titleBar) m_titleBar->setMasterVolume(next);
        applyMasterVolume(next);
    } else if (actionName == "VolumeDown") {
        const int next = std::clamp(
            m_radioModel.activeOutputVolumePercent() - 5, 0, 100);
        if (m_titleBar) m_titleBar->setMasterVolume(next);
        applyMasterVolume(next);
    } else if (actionName == "SplitMonitorTx") {
        // Monitor TX — hear where you are about to transmit. The controller
        // layer delivers presses only, with no release edge, so this TOGGLES
        // where the keyboard's "Monitor TX (Hold)" holds. Both drive the same
        // begin/end pair, so the two can be mixed without getting out of step.
        if (m_splitMonitor.active()) endSplitMonitor();
        else                      beginSplitMonitor();
    } else if (actionName == "SplitActiveSlice") {
        if (!m_splitActive) {
            if (SliceModel* source = activeSlice()) { enterSplit(source->sliceId()); }
        } else {
            disableSplit();
        }
    // ── RC-28 extended actions (#3323) ─────────────────────────────────────
    } else if (actionName == "TuneFast") {
        m_hidFastTune = !m_hidFastTune;
        if (m_hidFastTune) m_hidFineTune = false;
        // Do NOT write the LED here: this runs from the 600 ms hold timer while
        // the button is still physically held, and writing the LED mid-hold is
        // what broke the F1 LED. The post-release timer in the button handler
        // updates it once the button is up — same as FlexRC-28.
    } else if (actionName == "FineTune") {
        m_hidFineTune = !m_hidFineTune;
        if (m_hidFineTune) m_hidFastTune = false;
        // LED handled by the post-release timer, same as TuneFast above.
    } else if (actionName == "ModeCycle") {
        if (auto* s = activeSlice()) {
            static const char* kModes[] = {"LSB", "USB", "CW", "AM"};
            constexpr int kModeCount = static_cast<int>(std::size(kModes));
            const QString cur = s->mode().toUpper();
            int idx = -1;
            for (int i = 0; i < kModeCount; ++i)
                if (cur == kModes[i]) { idx = i; break; }
            // Unknown/extended mode (CWL, FM, DIGU…) → idx stays -1 so the cycle
            // starts cleanly at the first entry (LSB) rather than skipping it.
            s->setMode(kModes[(idx + 1) % kModeCount]);
        }
    } else if (actionName == "BandCycle") {
        if (auto* s = activeSlice()) {
            struct BandEntry { double freqMhz; const char* mode; };
            static const BandEntry kBands[] = {
                {1.900,  "LSB"}, {3.750,  "LSB"}, {5.3715, "USB"},
                {7.150,  "LSB"}, {10.120, "USB"}, {14.225, "USB"},
                {18.128, "USB"}, {21.285, "USB"}, {24.940, "USB"},
                {28.500, "USB"}, {50.150, "USB"},
            };
            static constexpr int kBandCount = static_cast<int>(std::size(kBands));
            const double cur = s->frequency();
            int idx = 0;
            double closest = std::numeric_limits<double>::max();
            for (int i = 0; i < kBandCount; ++i) {
                const double d = std::abs(cur - kBands[i].freqMhz);
                if (d < closest) { closest = d; idx = i; }
            }
            const auto& next = kBands[(idx + 1) % kBandCount];
            s->setMode(next.mode);
            applyTuneRequest(s, next.freqMhz, TuneIntent::CommandedTargetCenter, "rc28");
        }
    } else if (actionName == "SnapKHz") {
        if (auto* s = activeSlice()) {
            const double snapped = std::round(s->frequency() * 1000.0) / 1000.0;
            // 1e-9 MHz (1 mHz) tolerance: skip a redundant tune when already on
            // grid without being fooled by floating-point rounding noise.
            if (std::abs(snapped - s->frequency()) > 1e-9)
                applyTuneRequest(s, snapped, TuneIntent::CommandedTargetCenter, "rc28");
        }
    } else if (actionName == "Snap100kHz") {
        if (auto* s = activeSlice()) {
            const double snapped = std::round(s->frequency() * 10.0) / 10.0;
            if (std::abs(snapped - s->frequency()) > 1e-9)
                applyTuneRequest(s, snapped, TuneIntent::CommandedTargetCenter, "rc28");
        }
    } else if (actionName == "Snap500kHz") {
        if (auto* s = activeSlice()) {
            const double snapped = std::round(s->frequency() * 2.0) / 2.0;
            if (std::abs(snapped - s->frequency()) > 1e-9)
                applyTuneRequest(s, snapped, TuneIntent::CommandedTargetCenter, "rc28");
        }
    } else if (actionName == "Snap100Hz") {
        if (auto* s = activeSlice()) {
            const double snapped = std::round(s->frequency() * 10000.0) / 10000.0;
            if (std::abs(snapped - s->frequency()) > 1e-9)
                applyTuneRequest(s, snapped, TuneIntent::CommandedTargetCenter, "rc28");
        }
    } else if (actionName == "Snap500Hz") {
        if (auto* s = activeSlice()) {
            const double snapped = std::round(s->frequency() * 2000.0) / 2000.0;
            if (std::abs(snapped - s->frequency()) > 1e-9)
                applyTuneRequest(s, snapped, TuneIntent::CommandedTargetCenter, "rc28");
        }
    }
}
#endif

#ifdef HAVE_HIDAPI
// Render the full 800x100 touchscreen strip for the StreamDeck+.
// Four equal 200x100 sections, one per encoder. Each section shows the turn
// action on the top half and the push action + state on the bottom half.
static QByteArray renderTouchscreenJpeg(
    const std::array<QString,4>& turnLabels,
    const std::array<QString,4>& pushLabels,
    const std::array<QString,4>& stateTexts,
    const std::array<bool,4>&    active)
{
    constexpr int W = 800, H = 100, COLS = 4, COL_W = W / COLS;

    QImage img(W, H, QImage::Format_RGB32);
    img.fill(QColor(15, 15, 20));

    QPainter p(&img);
    p.setRenderHint(QPainter::TextAntialiasing);

    for (int i = 0; i < COLS; ++i) {
        const int x = i * COL_W;

        // Top half: turn action — dark blue tint
        p.fillRect(x, 0, COL_W - 1, 49, QColor(18, 28, 52));

        // Bottom half: push action — color indicates state
        QColor pushBg;
        if (active[i])                                       pushBg = QColor(10, 70, 10);
        else if (pushLabels[i].isEmpty())                    pushBg = QColor(12, 12, 16);
        else                                                 pushBg = QColor(45, 18, 18);
        p.fillRect(x, 51, COL_W - 1, H - 51, pushBg);

        // Divider line (1px, slightly lighter)
        p.fillRect(x + COL_W - 1, 0, 1, H, QColor(40, 40, 50));
        // Horizontal divider between top/bottom halves
        p.fillRect(x, 49, COL_W - 1, 2, QColor(35, 35, 45));

        // Turn label
        if (!turnLabels[i].isEmpty()) {
            QFont f;
            f.setPixelSize(20);
            f.setBold(true);
            p.setFont(f);
            p.setPen(Qt::white);
            p.drawText(QRect(x + 2, 0, COL_W - 4, 49), Qt::AlignCenter, turnLabels[i]);
        }

        // Push label + state
        if (!pushLabels[i].isEmpty()) {
            QFont f;
            f.setPixelSize(16);
            f.setBold(active[i]);
            p.setFont(f);
            const QString line = stateTexts[i].isEmpty()
                ? pushLabels[i]
                : pushLabels[i] + QLatin1String("  ") + stateTexts[i];
            p.setPen(active[i] ? QColor(120, 255, 120) : QColor(200, 200, 200));
            p.drawText(QRect(x + 2, 51, COL_W - 4, H - 51), Qt::AlignCenter, line);
        }
    }

    p.end();

    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "JPEG", 92);
    return bytes;
}

// Render a 120x120 JPEG label for a single StreamDeck+ LCD key.
static QByteArray renderKeyImageJpeg(const QString& label, const QColor& bg)
{
    QImage img(120, 120, QImage::Format_RGB32);
    img.fill(bg);

    if (!label.isEmpty()) {
        QPainter p(&img);
        p.setRenderHint(QPainter::TextAntialiasing);
        QFont f;
        f.setPixelSize(label.length() > 6 ? 22 : 28);
        f.setBold(true);
        p.setFont(f);
        p.setPen(Qt::white);
        p.drawText(QRect(4, 4, 112, 112), Qt::AlignCenter | Qt::TextWordWrap, label);
    }

    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "JPEG", 90);
    return bytes;
}

void MainWindow::refreshStreamDeckLabels()
{
    if (!m_hidEncoder || !m_hidEncoder->isOpen() || !m_hidEncoder->isStreamDeckPlus())
        return;

    static const QHash<QString, QString> kShortLabels{
        {QStringLiteral("WheelFrequency"),      QStringLiteral("TUNE")},
        {QStringLiteral("WheelRit"),            QStringLiteral("RIT")},
        {QStringLiteral("WheelXit"),            QStringLiteral("XIT")},
        {QStringLiteral("WheelVolume"),         QStringLiteral("VOL")},
        {QStringLiteral("WheelSliceAudio"),     QStringLiteral("S.VOL")},
        {QStringLiteral("WheelHeadphoneVolume"),QStringLiteral("H.VOL")},
        {QStringLiteral("WheelAgcT"),           QStringLiteral("AGC-T")},
        {QStringLiteral("WheelApf"),            QStringLiteral("APF")},
        {QStringLiteral("WheelCwSpeed"),        QStringLiteral("CW SPD")},
        {QStringLiteral("WheelPower"),          QStringLiteral("RF PWR")},
        {QStringLiteral("StepCycle"),           QStringLiteral("STEP")},
        {QStringLiteral("ToggleRit"),           QStringLiteral("RIT")},
        {QStringLiteral("ToggleXit"),           QStringLiteral("XIT")},
        {QStringLiteral("ToggleMox"),           QStringLiteral("MOX")},
        {QStringLiteral("ToggleMute"),          QStringLiteral("MUTE")},
        {QStringLiteral("ToggleLock"),          QStringLiteral("LOCK")},
        {QStringLiteral("None"),                {}},
    };

    static const char* kTurnDflt[4] = {"WheelFrequency","WheelRit","WheelXit","WheelVolume"};
    static const char* kPushDflt[4] = {"StepCycle","ToggleRit","ToggleXit","None"};

    auto& settings = AppSettings::instance();
    auto* slice    = activeSlice();
    const bool ritOn = slice && slice->ritOn();
    const bool xitOn = slice && slice->xitOn();

    std::array<QString,4> turnLabels, pushLabels, stateTexts;
    std::array<bool,4> activeFlags{};

    for (int i = 0; i < 4; ++i) {
        const QString turnId = settings.value(QString("HidEncoderAction%1").arg(i),
                                              QString::fromLatin1(kTurnDflt[i])).toString();
        turnLabels[i] = kShortLabels.value(turnId, turnId.left(6).toUpper());

        const QString pushId = settings.value(QString("HidEncoderPushAction%1").arg(i),
                                              QString::fromLatin1(kPushDflt[i])).toString();
        pushLabels[i] = kShortLabels.value(pushId, pushId.left(6).toUpper());

        if (pushId == QLatin1String("ToggleRit")) {
            activeFlags[i] = ritOn;
            stateTexts[i]  = ritOn ? QStringLiteral("ON") : QStringLiteral("OFF");
        } else if (pushId == QLatin1String("ToggleXit")) {
            activeFlags[i] = xitOn;
            stateTexts[i]  = xitOn ? QStringLiteral("ON") : QStringLiteral("OFF");
        }
        // StepCycle and others: no state text, not "active"
    }

    QByteArray tsImg = renderTouchscreenJpeg(turnLabels, pushLabels, stateTexts, activeFlags);

    // Build labeled 120x120 images for the 8 LCD keys
    // Both split keys share one background: Monitor TX is part of split.
    static const QColor kSplitKeyBg(60, 40, 10);
    static const QHash<QString, QColor> kKeyBgColors{
        {QStringLiteral("ToggleMox"),        QColor(70, 20, 20)},
        {QStringLiteral("ToggleTune"),       QColor(70, 20, 20)},
        {QStringLiteral("ToggleRit"),        QColor(20, 55, 20)},
        {QStringLiteral("ToggleXit"),        QColor(20, 55, 20)},
        {QStringLiteral("ClearRit"),         QColor(20, 40, 20)},
        {QStringLiteral("ClearXit"),         QColor(20, 40, 20)},
        {QStringLiteral("VolumeUp"),         QColor(40, 20, 60)},
        {QStringLiteral("VolumeDown"),       QColor(40, 20, 60)},
        {QStringLiteral("SplitActiveSlice"), kSplitKeyBg},
        {QStringLiteral("SplitMonitorTx"),   kSplitKeyBg},
    };
    static const QHash<QString, QString> kKeyShortLabels{
        {QStringLiteral("None"),             {}},
        {QStringLiteral("ToggleMox"),        QStringLiteral("MOX")},
        {QStringLiteral("ToggleTune"),       QStringLiteral("TUNE")},
        {QStringLiteral("ToggleRit"),        QStringLiteral("RIT")},
        {QStringLiteral("ToggleXit"),        QStringLiteral("XIT")},
        {QStringLiteral("ClearRit"),         QStringLiteral("CLR\nRIT")},
        {QStringLiteral("ClearXit"),         QStringLiteral("CLR\nXIT")},
        {QStringLiteral("StepUp"),           QStringLiteral("STEP\nUP")},
        {QStringLiteral("StepDown"),         QStringLiteral("STEP\nDN")},
        {QStringLiteral("ToggleMute"),       QStringLiteral("MUTE")},
        {QStringLiteral("ToggleLock"),       QStringLiteral("LOCK")},
        {QStringLiteral("ToggleApf"),        QStringLiteral("APF")},
        {QStringLiteral("ToggleAgc"),        QStringLiteral("AGC")},
        {QStringLiteral("BandZoom"),         QStringLiteral("BAND\nZOOM")},
        {QStringLiteral("SegmentZoom"),      QStringLiteral("SEG\nZOOM")},
        {QStringLiteral("NextSlice"),        QStringLiteral("NEXT\nSLICE")},
        {QStringLiteral("PrevSlice"),        QStringLiteral("PREV\nSLICE")},
        {QStringLiteral("VolumeUp"),         QStringLiteral("VOL +")},
        {QStringLiteral("VolumeDown"),       QStringLiteral("VOL -")},
        {QStringLiteral("SplitActiveSlice"), QStringLiteral("SPLIT")},
        {QStringLiteral("SplitMonitorTx"),   QStringLiteral("MON\nTX")},
    };
    const QColor kDefaultKeyBg(20, 28, 45);

    QVector<QByteArray> keyImages(8);
    for (int i = 0; i < 8; ++i) {
        const QString actionId = settings.value(QString("HidKeyAction%1").arg(i),
                                                QStringLiteral("None")).toString();
        const QString lbl = kKeyShortLabels.value(actionId, actionId.left(8).toUpper());
        const QColor  bg  = kKeyBgColors.value(actionId, kDefaultKeyBg);
        keyImages[i] = renderKeyImageJpeg(lbl, bg);
    }

    QMetaObject::invokeMethod(m_hidEncoder,
        [enc=m_hidEncoder, ts=tsImg, keys=keyImages]() {
            enc->setTouchscreenImage(ts);
            enc->setKeyImages(keys);
        }, Qt::QueuedConnection);
}
#endif

int MainWindow::injectMidiVfoCcForAutomation(int value)
{
    if (value < 0 || value > 127) {
        return 2;
    }
#ifdef HAVE_MIDI
    if (!m_midiControl) {
        return 1;
    }

    // Only block-queue when m_midiControl is genuinely on another thread — a
    // same-thread BlockingQueuedConnection deadlocks, and a dead/quitting
    // ext-ctrl event loop would hang the GUI (same guard idiom as the audio
    // snapshot verbs in AutomationServer). m_midiControl normally lives on
    // m_extCtrlThread, but don't assume it.
    QThread* mgrThread = m_midiControl->thread();
    const Qt::ConnectionType conn =
        (!mgrThread || mgrThread == QThread::currentThread())
            ? Qt::DirectConnection
            : Qt::BlockingQueuedConnection;
    bool accepted = false;
    const bool invoked = QMetaObject::invokeMethod(
        m_midiControl, "injectVfoCcForAutomation", conn,
        Q_RETURN_ARG(bool, accepted), Q_ARG(int, value));
    return invoked && accepted ? 0 : 1;
#else
    Q_UNUSED(value)
    return 1;
#endif
}

void MainWindow::applyFlexControlWheelAction(const QString& actionId, int steps)
{
    if (steps == 0 || !UlanziDialMappings::isKnownWheelAction(actionId))
        return;

    if (actionId == "WheelFrequency") {
        auto* s = activeSlice();
        if (!s) return;
        if (s->isLocked()) {
            s->notifyTuneBlockedByLock();
            // Drop queued tuning so unlock does not replay stale wheel input.
            m_flexTargetMhz = -1.0;
            return;
        }
        auto* sw = spectrumForSlice(s);
        const int stepHz = sw ? sw->stepSize()
                              : (s->stepHz() > 0 ? s->stepHz() : 100);
        if (m_flexTargetMhz < 0.0 ||
            (!m_flexCoalesceTimer.isActive() &&
             std::abs(m_flexTargetMhz - s->frequency()) > 0.001)) {
            // Snap the base to the active step grid so encoder ticks land on
            // clean multiples even when the slice frequency is off-grid
            // (e.g. after a step-size change or a typed entry). Mirrors the
            // MIDI tune-knob path at the top of this file (#3260).
            const long long curHz =
                static_cast<long long>(std::round(s->frequency() * 1e6));
            const long long snapped = stepHz > 0
                ? ((curHz + stepHz / 2) / stepHz) * stepHz
                : curHz;
            m_flexTargetMhz = snapped / 1e6;
        }
        m_flexTargetMhz += steps * stepHz / 1e6;
        pushSliceFrequencyToOverlays(s, m_flexTargetMhz);
        if (!m_flexCoalesceTimer.isActive())
            m_flexCoalesceTimer.start();
    } else if (actionId == "WheelRit") {
        if (auto* s = activeSlice()) {
            const int hz = std::clamp(s->ritFreq() + steps * 10, -9999, 9999);
            s->setRit(true, hz);
#ifdef HAVE_HIDAPI
            triggerTMate2Overlay(TMate2Overlay::Rit, hz);
#endif
        }
    } else if (actionId == "WheelXit") {
        if (auto* s = activeSlice()) {
            const int hz = std::clamp(s->xitFreq() + steps * 10, -9999, 9999);
            s->setXit(true, hz);
#ifdef HAVE_HIDAPI
            triggerTMate2Overlay(TMate2Overlay::Xit, hz);
#endif
        }
    } else if (actionId == "WheelVolume" || actionId == "WheelMasterAf") {
        // Route to master volume to match SmartSDR behavior (#2921).
        // "WheelMasterAf" is the legacy action name from #2888; accepted
        // here for back-compat with saved FlexControl bindings made
        // before the #2986 consolidation but routes to the same code path.
        const int current = m_radioModel.activeOutputVolumePercent();
        const int next = std::clamp(current + steps * 2, 0, 100);
        if (m_titleBar)
            m_titleBar->setMasterVolume(next);
        applyMasterVolume(next);
#ifdef HAVE_HIDAPI
        triggerTMate2Overlay(TMate2Overlay::Volume, next);
#endif
    } else if (actionId == "WheelSliceAudio") {
        if (auto* s = activeSlice()) {
            const float next = std::clamp(s->audioGain() + steps * 2.0f, 0.0f, 100.0f);
            AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
            s->setAudioGain(next);
#ifdef HAVE_HIDAPI
            triggerTMate2Overlay(TMate2Overlay::Volume, static_cast<int>(next));
#endif
        }
    } else if (actionId == "WheelHeadphoneVolume") {
        // A radio with no headphone output: the title-bar pair is dimmed with
        // its reason, and the wheel refuses the same way rather than moving a
        // dimmed slider (MixerControlAvailability.h).
        if (!headphoneControlsAvailable(m_radioModel.isConnected(),
                                        m_radioModel.hasCommandPlane())) {
            qCWarning(lcDevices) << "WheelHeadphoneVolume refused:"
                                 << "this radio has no headphone output";
            showUnsupportedControlNotice();
            return;
        }
        const int next = std::clamp(m_radioModel.headphoneGain() + steps * 2, 0, 100);
        if (m_titleBar)
            m_titleBar->setHeadphoneVolume(next);
        m_radioModel.setHeadphoneGain(next);
#ifdef HAVE_HIDAPI
        triggerTMate2Overlay(TMate2Overlay::Volume, next);
#endif
    } else if (actionId == "WheelAgcT") {
        if (auto* s = activeSlice()) {
            // #5384: with AGC off the knob is agc_off_level, as on the slider.
            const int next = std::clamp(
                s->agcTKnobLevel() + steps,
                agcThresholdMinimumForSlice(s),
                agcThresholdMaximumForSlice(s));
            s->setAgcTKnobLevel(next);
#ifdef HAVE_HIDAPI
            triggerTMate2Overlay(
                TMate2Overlay::Agc, agcThresholdOverlayValue(s, next));
#endif
        }
    } else if (actionId == "WheelApf") {
        if (auto* s = activeSlice()) {
            // APF level only reaches audio with APF engaged (#4658), so with it
            // off this is a no-op plus a notice explaining why, shown as a
            // transient card on the slice's pan (status bar only if there is no
            // pan; its temporary messages hide the permanent widgets, #4649).
            // TMate 2 also shows it on its display. APF is CW-only, so stay
            // silent in other modes.
            if (!isCwMode(s->mode()))
                return;
            if (!s->apfOn()) {
                // One notice per window, not one per detent: a timed card is
                // not deduplicated by the overlay (its re-assert early-out is
                // for untimed cards only), so each re-upsert would re-sort it
                // to the top of the stack and relayout the others under a
                // spinning knob — the #4649 objection, moved to a better
                // surface. Show once, then stay quiet until it has expired.
                constexpr int kApfOffHintMs = 1500;
                const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
                if (nowMs < m_apfOffHintUntilMs)
                    return;
                m_apfOffHintUntilMs = nowMs + kApfOffHintMs;
                if (SpectrumWidget* sw = spectrumForSlice(s)) {
                    // Own id and Info tone: this is a control hint, not a
                    // warning, and it must neither evict nor be evicted by
                    // the TX-filter ("txfilter.audio-loss") or interlock
                    // cards — re-keying only replaces an earlier APF hint.
                    PanadapterOverlayMessage card;
                    card.id = QStringLiteral("apf.level-off");
                    card.title = QStringLiteral("APF level");
                    card.detail = QStringLiteral("Turn APF on first");
                    card.timeoutMs = kApfOffHintMs;
                    card.dismissible = true;
                    card.tone = PanadapterOverlayMessageTone::Info;
                    sw->upsertOverlayMessage(std::move(card));
                } else {
                    // Null-pan edge only: spectrumForSlice() still returns a
                    // (hidden) widget in minimal mode, so that layout lands in
                    // the branch above with nothing on screen — see the
                    // comment at the top of this block.
                    statusBar()->showMessage(
                        QStringLiteral("APF level: turn APF on first"), kApfOffHintMs);
                }
#ifdef HAVE_HIDAPI
                triggerTMate2TextOverlay(QStringLiteral("APF OFF"));
#endif
                return;
            }
            const int next = std::clamp(s->apfLevel() + steps, 0, 100);
            s->setApfLevel(next);
#ifdef HAVE_HIDAPI
            triggerTMate2Overlay(TMate2Overlay::Apf, next);
#endif
        }
    } else if (actionId == "NextSlice" || actionId == "PrevSlice") {
        const auto& slices = m_radioModel.slices();
        if (slices.size() <= 1) return;
        int idx = 0;
        for (int i = 0; i < slices.size(); ++i) {
            if (slices[i]->sliceId() == m_activeSliceId) { idx = i; break; }
        }
        const int direction = actionId == "PrevSlice" ? -1 : 1;
        int next = (idx + steps * direction) % slices.size();
        if (next < 0)
            next += slices.size();
        setActiveSlice(slices[next]->sliceId());
    } else if (actionId == "WheelPower") {
        auto& tx = m_radioModel.transmitModel();
        const int next = std::clamp(tx.rfPower() + steps, 0, 100);
        tx.setRfPower(next);
#ifdef HAVE_HIDAPI
        triggerTMate2Overlay(TMate2Overlay::Power, next);
#endif
    } else if (actionId == "WheelCwSpeed") {
        auto& tx = m_radioModel.transmitModel();
        const int next = std::clamp(tx.cwSpeed() + steps, 5, 100);
        tx.setCwSpeed(next);
#ifdef HAVE_HIDAPI
        triggerTMate2Overlay(TMate2Overlay::Wpm, next);
#endif
    } else if (actionId == "BandZoom") {
        setPanZoomMode(/*segmentZoom=*/false, steps > 0);
    } else if (actionId == "SegmentZoom") {
        setPanZoomMode(/*segmentZoom=*/true, steps > 0);
    } else if (actionId == "FilterWidth") {
        if (auto* rx = m_appletPanel->rxApplet()) {
            rx->stepFilterWidth(steps);
        }
    } else if (actionId == "PanadapterZoom") {
        // Rotary dial uses a finer per-detent factor (kRotaryPanZoomFactor vs
        // keyboard kPanZoomFactor in MainWindowHelpers.h) for smooth spins.
        const double baseFactor = steps > 0 ? (1.0 / kRotaryPanZoomFactor) : kRotaryPanZoomFactor;
        const double factor = std::pow(baseFactor, std::abs(steps));
        zoomActivePanadapter(factor);
    } else if (actionId == "WheelRfGain") {
        if (auto* s = activeSlice()) {
            if (!s->panId().isEmpty()) {
                auto* pan = m_radioModel.panadapter(s->panId());
                const int low = pan ? pan->rfGainLow() : -8;
                const int high = pan ? pan->rfGainHigh() : 32;
                const int step = (pan && pan->rfGainStep() > 0) ? pan->rfGainStep() : 8;
                const int current = pan ? pan->rfGain() : static_cast<int>(s->rfGain());
                const int next = std::clamp(current + steps * step, low, high);
                m_radioModel.setPanRfGainFor(s->panId(), next);
                if (auto* sw = spectrumForSlice(s)) {
                    sw->setRfGain(next);
                    if (auto* menu = sw->overlayMenu()) {
                        menu->setRfGain(next);
                    }
                    auto& settings = AppSettings::instance();
                    settings.setValue(rfGainSettingsKey(sw), QString::number(next));
                    settings.save();
                }
            }
        }
    }
}

QJsonObject MainWindow::buildControlDevicesSnapshot() const
{
    auto stringArray = [](const QStringList& values) {
        QJsonArray array;
        for (const QString& value : values)
            array.append(value);
        return array;
    };

    auto buttonBindings = [](const QString& prefix, int buttonCount) {
        static const char* kActionNames[] = {"tap", "double_tap", "hold"};
        QJsonArray bindings;
        auto& settings = AppSettings::instance();
        for (int button = 1; button <= buttonCount; ++button) {
            for (int action = 0; action < 3; ++action) {
                const QString key = QString("%1Btn%2Action%3").arg(prefix).arg(button).arg(action);
                const QString mappedAction = settings.value(key, "None").toString();
                if (mappedAction == QStringLiteral("None"))
                    continue;
                QJsonObject obj;
                obj["button"] = button;
                obj["gesture"] = kActionNames[action];
                obj["action"] = mappedAction;
                bindings.append(obj);
            }
        }
        return bindings;
    };

    auto addTarget = [this](QJsonObject* obj) {
        if (m_activeSliceId >= 0)
            (*obj)["target_slice_id"] = m_activeSliceId;
        else
            (*obj)["target_slice_id"] = QJsonValue();
        (*obj)["target_scope"] = "active_slice";
    };

    auto flexWheelModeName = [](FlexWheelMode mode) {
        switch (mode) {
        case FlexWheelMode::Frequency: return QStringLiteral("Frequency");
        case FlexWheelMode::Volume:    return QStringLiteral("Volume");
        case FlexWheelMode::Power:     return QStringLiteral("Power");
        case FlexWheelMode::Rit:       return QStringLiteral("Rit");
        case FlexWheelMode::Xit:       return QStringLiteral("Xit");
        case FlexWheelMode::SliceAudio:
            return QStringLiteral("SliceAudio");
        case FlexWheelMode::HeadphoneVolume:
            return QStringLiteral("HeadphoneVolume");
        case FlexWheelMode::AgcT:      return QStringLiteral("AgcT");
        case FlexWheelMode::Apf:       return QStringLiteral("Apf");
        case FlexWheelMode::CwSpeed:   return QStringLiteral("CwSpeed");
        }
        return QStringLiteral("Unknown");
    };

    const bool activeSliceAvailable = activeSlice() != nullptr;
    QJsonArray devices;
    int activeDeviceCount = 0;

    auto appendDevice = [&devices, &activeDeviceCount](QJsonObject device) {
        if (device["active"].toBool())
            ++activeDeviceCount;
        devices.append(device);
    };

#ifdef HAVE_SERIALPORT
    {
        const bool active = m_flexControl && m_flexControl->isOpen();
        QJsonObject flex;
        flex["type"] = "FlexControl";
        flex["available"] = true;
        flex["active"] = active;
        flex["active_for_current_slice"] = active && activeSliceAvailable;
        flex["bus_type"] = "USB";
        flex["transport"] = "USB serial";
        flex["wheel_mode"] = flexWheelModeName(m_flexWheelMode);
        flex["port_name"] = (m_flexControl && active)
            ? m_flexControl->portName()
            : AppSettings::instance().value("FlexControlPort").toString();
        flex["auto_detect"] = AppSettings::instance().value("FlexControlAutoDetect", "True").toString() == "True";
        flex["invert_direction"] = AppSettings::instance().value("FlexControlInvertDir", "False").toString() == "True";
        flex["button_bindings"] = buttonBindings(QStringLiteral("FlexControl"), 4);
        addTarget(&flex);
        flex["detail"] = active
            ? QString("Flex wheel controls %1 on the active slice").arg(flex["wheel_mode"].toString())
            : QStringLiteral("FlexControl is not connected");
        appendDevice(flex);
    }
#else
    appendDevice(QJsonObject{
        {"type", "FlexControl"},
        {"available", false},
        {"active", false},
        {"active_for_current_slice", false},
        {"bus_type", "USB"},
        {"detail", "Qt SerialPort support is not compiled in"}
    });
#endif

#ifdef HAVE_HIDAPI
    {
        const bool active = m_hidEncoder && m_hidEncoder->isOpen();
        QJsonObject hid;
        hid["type"] = "USB HID Wheel";
        hid["available"] = true;
        hid["active"] = active;
        hid["active_for_current_slice"] = active && activeSliceAvailable;
        hid["bus_type"] = "USB";
        hid["transport"] = "hidapi";
        hid["device_name"] = m_hidEncoder ? m_hidEncoder->deviceName() : QString();
        hid["vendor_id"] = (m_hidEncoder && m_hidEncoder->vendorId() != 0)
            ? QString("0x%1").arg(m_hidEncoder->vendorId(), 4, 16, QChar('0'))
            : QString();
        hid["product_id"] = (m_hidEncoder && m_hidEncoder->productId() != 0)
            ? QString("0x%1").arg(m_hidEncoder->productId(), 4, 16, QChar('0'))
            : QString();
        hid["auto_detect"] = AppSettings::instance().value("HidEncoderAutoDetect", "True").toString() == "True";
        hid["invert_direction"] = AppSettings::instance().value("HidEncoderInvertDir", "False").toString() == "True";
        hid["button_bindings"] = buttonBindings(QStringLiteral("HidEncoder"), 16);
        addTarget(&hid);
        hid["detail"] = active
            ? QString("HID wheel `%1` tunes the active slice").arg(hid["device_name"].toString())
            : QStringLiteral("No supported HID wheel is connected");
        appendDevice(hid);
    }
#else
    appendDevice(QJsonObject{
        {"type", "USB HID Wheel"},
        {"available", false},
        {"active", false},
        {"active_for_current_slice", false},
        {"bus_type", "USB"},
        {"detail", "hidapi support is not compiled in"}
    });
#endif

#ifdef HAVE_MIDI
    {
        auto messageTypeName = [](MidiBinding::MsgType type) {
            switch (type) {
            case MidiBinding::CC:        return QStringLiteral("CC");
            case MidiBinding::NoteOn:    return QStringLiteral("NoteOn");
            case MidiBinding::NoteOff:   return QStringLiteral("NoteOff");
            case MidiBinding::PitchBend: return QStringLiteral("PitchBend");
            }
            return QStringLiteral("Unknown");
        };

        auto bindingScope = [](const QString& paramId, const QString& category) {
            if (paramId.startsWith(QStringLiteral("rx."))
                || paramId == QStringLiteral("global.nextSlice")
                || paramId == QStringLiteral("global.prevSlice")) {
                return QStringLiteral("active_slice");
            }
            if (category == QStringLiteral("Global"))
                return QStringLiteral("global");
            if (category == QStringLiteral("TX") || category == QStringLiteral("Phone/CW"))
                return QStringLiteral("transmit");
            return category.toLower();
        };

        const bool active = m_midiControl && m_midiControl->isOpen();
        QJsonArray bindings;
        int sliceBindingCount = 0;
        if (m_midiControl) {
            for (const MidiBinding& binding : m_midiControl->bindings()) {
                const MidiParam* param = m_midiControl->findParam(binding.paramId);
                const QString category = param ? param->category : QString();
                const QString scope = bindingScope(binding.paramId, category);
                if (scope == QStringLiteral("active_slice"))
                    ++sliceBindingCount;

                QJsonObject obj;
                obj["source"] = binding.sourceDisplayName();
                obj["channel"] = binding.channel < 0
                    ? QStringLiteral("any")
                    : QString::number(binding.channel + 1);
                obj["message_type"] = messageTypeName(binding.msgType);
                obj["number"] = binding.number;
                obj["param_id"] = binding.paramId;
                obj["param_name"] = param ? param->displayName : binding.paramId;
                obj["category"] = category;
                obj["relative"] = binding.relative;
                obj["inverted"] = binding.inverted;
                obj["scope"] = scope;
                bindings.append(obj);
            }
        }

        QJsonObject midi;
        midi["type"] = "MIDI Controller";
        midi["available"] = true;
        midi["active"] = active;
        midi["active_for_current_slice"] = active && activeSliceAvailable && sliceBindingCount > 0;
        midi["bus_type"] = "Unknown";
        midi["transport"] = "RtMidi";
        midi["port_name"] = m_midiControl ? m_midiControl->currentPortName() : QString();
        midi["available_ports"] = m_midiControl ? stringArray(m_midiControl->availablePorts()) : QJsonArray{};
        midi["binding_count"] = bindings.size();
        midi["slice_binding_count"] = sliceBindingCount;
        midi["bindings"] = bindings;
        addTarget(&midi);
        midi["detail"] = active
            ? QString("MIDI port `%1` has %2 active-slice binding(s)")
                  .arg(midi["port_name"].toString())
                  .arg(sliceBindingCount)
            : QStringLiteral("MIDI controller is not connected");
        appendDevice(midi);
    }
#else
    appendDevice(QJsonObject{
        {"type", "MIDI Controller"},
        {"available", false},
        {"active", false},
        {"active_for_current_slice", false},
        {"bus_type", "Unknown"},
        {"detail", "MIDI support is not compiled in"}
    });
#endif

    QJsonObject snapshot;
    snapshot["available"] = true;
    snapshot["target_scope"] = "active_slice";
    snapshot["active_slice_available"] = activeSliceAvailable;
    if (m_activeSliceId >= 0)
        snapshot["target_slice_id"] = m_activeSliceId;
    else
        snapshot["target_slice_id"] = QJsonValue();
    snapshot["active_device_count"] = activeDeviceCount;
    snapshot["devices"] = devices;
    snapshot["note"] = "External wheel controls operate on the current active slice unless a binding changes slices.";
    return snapshot;
}

#ifdef HAVE_MIDI
bool MainWindow::dispatchScopedMidiTx(const QString& id, float value,
                                     const std::shared_ptr<TxController>& controller)
{
    return dispatchMidiTxInput(id, value, m_radioModel, controller,
        [this](const QString& action, bool press, const std::shared_ptr<TxController>& source) {
            (void)handleScopedCwMomentaryShortcut(action, press, source, false);
        });
}

// ANAN fork build 786: one detent of the MIDI RIT knob = the flag's RIT step.
static void midiRitKnobSteps(SliceModel* s, int steps)
{
    constexpr int kRitStepHz = 10;   // VfoWidget's RIT_STEP_HZ
    if (!s || steps == 0)
        return;
    s->setRit(s->ritOn(), s->ritFreq() + steps * kRitStepHz);
}

// ANAN fork build 807: the same for XIT.
// ANAN fork build 883 (operator, 28.11: "users keep saying something is
// missing in our MIDI -- compare with Thetis"): Thetis' Filter High / Filter
// Low / FilterBandwidth / Filter Shift knobs, for the active receiver's
// filter. One detent = 50 Hz (the width: 25 Hz on each side); the passband
// never narrower than 50 Hz, the edges within +-12 kHz of the carrier.
enum class MidiFilterKnob { Low, High, Width, Shift };
static void midiFilterKnobSteps(SliceModel* s, MidiFilterKnob knob, int steps)
{
    if (!s || steps == 0)
        return;
    constexpr int kStepHz = 50;
    constexpr int kMinWidthHz = 50;
    constexpr int kEdgeHz = 12000;
    int lo = s->filterLow();
    int hi = s->filterHigh();
    switch (knob) {
    case MidiFilterKnob::Low:
        lo = std::clamp(lo + steps * kStepHz, -kEdgeHz, hi - kMinWidthHz);
        break;
    case MidiFilterKnob::High:
        hi = std::clamp(hi + steps * kStepHz, lo + kMinWidthHz, kEdgeHz);
        break;
    case MidiFilterKnob::Width: {
        const int half = steps * kStepHz / 2;
        const int centre2 = lo + hi;   // twice the centre, exact
        int width = std::max(kMinWidthHz, (hi - lo) + 2 * half);
        width = std::min(width, 2 * kEdgeHz);
        lo = (centre2 - width) / 2;
        hi = lo + width;
        if (lo < -kEdgeHz) { hi += -kEdgeHz - lo; lo = -kEdgeHz; }
        if (hi > kEdgeHz) { lo -= hi - kEdgeHz; hi = kEdgeHz; }
        break;
    }
    case MidiFilterKnob::Shift: {
        int d = steps * kStepHz;
        d = std::clamp(d, -kEdgeHz - lo, kEdgeHz - hi);
        lo += d;
        hi += d;
        break;
    }
    }
    if (lo != s->filterLow() || hi != s->filterHigh())
        s->setFilterWidth(lo, hi);
}

// Build 884 (operator, 28.11): Thetis' TX Filter High / TX Filter Low knobs.
// 50 Hz a detent, the passband 100 Hz at least, 0 ... 10 kHz.
static void midiTxFilterKnobSteps(TransmitModel& tx, bool high, int steps)
{
    if (steps == 0)
        return;
    constexpr int kStepHz = 50;
    constexpr int kMinWidthHz = 100;
    constexpr int kMaxHz = 10000;
    int lo = tx.txFilterLow();
    int hi = tx.txFilterHigh();
    if (high)
        hi = std::clamp(hi + steps * kStepHz, lo + kMinWidthHz, kMaxHz);
    else
        lo = std::clamp(lo + steps * kStepHz, 0, hi - kMinWidthHz);
    if (lo != tx.txFilterLow() || hi != tx.txFilterHigh())
        tx.setTxFilter(lo, hi);
}

static void midiXitKnobSteps(SliceModel* s, int steps)
{
    constexpr int kXitStepHz = 10;   // VfoWidget's RIT_STEP_HZ (XIT uses it too)
    if (!s || steps == 0)
        return;
    s->setXit(s->xitOn(), s->xitFreq() + steps * kXitStepHz);
}

void MainWindow::registerMidiParams()
{
    using P = MidiParamType;
    // Setters/getters stored on MainWindow for main-thread dispatch (#502).
    // MidiControlManager gets metadata only (no lambdas that capture main-thread objects).
    auto reg = [this](const char* id, const char* name, const char* cat,
                      MidiParamType type, float lo, float hi,
                      std::function<void(float)> setter,
                      std::function<float()> getter = {}) {
        m_midiSetters[id] = setter;
        if (getter) m_midiGetters[id] = getter;
        m_midiControl->registerParam({id, name, cat, type, lo, hi, std::move(setter), std::move(getter)});
    };

    // ── RX ──────────────────────────────────────────────────────────────
    reg("rx.afGain", "AF Gain", "RX", P::Slider, 0, 200,
        [this](float v) {
            AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
            if (auto* s = activeSlice()) s->setAudioGain(v);
        },
        [this]() -> float { auto* s = activeSlice(); return s ? s->audioGain() : 0; });

    reg("rx.squelch", "Squelch Level", "RX", P::Slider, 0, 100,
        [this](float v) {
            if (auto* s = activeSlice()) {
                s->setManualSquelch(s->receiveSquelchOn(), static_cast<int>(v));
            }
        },
        [this]() -> float {
            auto* s = activeSlice();
            return s ? s->receiveSquelchLevel() : 0;
        });

    reg("rx.agcThreshold", "AGC Threshold", "RX", P::Slider, 0, 100,
        [this](float v) {
            if (auto* s = activeSlice()) {
                // #5384: agc_off_level while AGC is off, agc_threshold otherwise.
                s->setAgcTKnobLevel(controllerValueToAgcThreshold(s, v));
            }
        },
        [this]() -> float {
            return agcThresholdToControllerValue(activeSlice());
        });

    reg("rx.audioPan", "Audio Pan", "RX", P::Slider, 0, 100,
        [this](float v) {
            AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
            if (auto* s = activeSlice()) s->setAudioPan(static_cast<int>(v));
        },
        [this]() -> float { auto* s = activeSlice(); return s ? s->audioPan() : 50; });

    reg("rx.nbEnable", "Noise Blanker", "RX", P::Toggle, 0, 1,
        [this](float v) { if (auto* s = activeSlice()) s->setNb(v > 0.5f); },
        [this]() -> float { auto* s = activeSlice(); return s && s->nbOn() ? 1 : 0; });

    reg("rx.adaptiveFilter", "Adaptive RX Filter", "RX", P::Toggle, 0, 1,
        [this](float v) {
            auto* s = activeSlice();
            if (!s) return;
            const bool on = v > 0.5f;
            // Only meaningful on SSB — enabling on a non-SSB slice would latch a
            // hidden 'enabled' state the operator can't see or clear (the
            // controls are SSB-only). Disabling is always allowed. (#3945 review)
            if (on && s->mode() != QStringLiteral("USB")
                   && s->mode() != QStringLiteral("LSB")) {
                return;
            }
            s->setAdaptiveFilterEnabled(on);
        },
        [this]() -> float { auto* s = activeSlice(); return s && s->adaptiveFilterEnabled() ? 1 : 0; });

    // The RADIO's own NR and ANF, refused where the radio has none (HL2,
    // ANAN, RTL: the VFO hides these buttons). The host modules (NR2, RN2,
    // NR4, DFNR) have their own parameters below.
    // ANAN fork build 610: on an ANAN "NR" is the RX applet's noise
    // reduction button of the selected receiver (its method NR2 / NNR / DFNR).
    reg("rx.nrEnable", "Noise Reduction", "RX", P::Toggle, 0, 1,
        [this](float v) {
            if (ananUsesWdspNr2()) {
                ananSetReceiverNr(-1, v > 0.5f);
                return;
            }
            if (auto* s = activeSlice()) {
                if (!m_radioModel.requestRadioNoiseReduction(s, v > 0.5f)) {
                    showUnsupportedControlNotice();
                }
            }
        },
        [this]() -> float {
            if (ananUsesWdspNr2())
                return ananReceiverNrOn() ? 1 : 0;
            auto* s = activeSlice();
            return s && s->nrOn() ? 1 : 0;
        });

    reg("rx.anfEnable", "Auto Notch", "RX", P::Toggle, 0, 1,
        [this](float v) {
            if (auto* s = activeSlice()) {
                if (!m_radioModel.requestRadioAutoNotch(s, v > 0.5f)) {
                    showUnsupportedControlNotice();
                }
            }
        },
        [this]() -> float { auto* s = activeSlice(); return s && s->anfOn() ? 1 : 0; });

    // ANAN fork build 863 (operator, 28.11: "there are no APF and BIN buttons
    // in MIDI"). APF: the VFO's CW audio peaking filter of the active
    // receiver; switching it on only in CW (the button is CW-only there, an
    // "on" elsewhere would latch a state nobody can see), off always.
    reg("rx.apfEnable", "APF (CW Peak Filter)", "RX", P::Toggle, 0, 1,
        [this](float v) {
            auto* s = activeSlice();
            if (!s)
                return;
            const bool on = v > 0.5f;
            if (on && s->mode() != QStringLiteral("CW") && s->mode() != QStringLiteral("CWL"))
                return;
            s->setApf(on);
        },
        [this]() -> float { auto* s = activeSlice(); return s && s->apfOn() ? 1 : 0; });

    // Build 863: BIN, the RX applet's binaural audio of the active receiver
    // (ANAN; AnanUiState per receiver, as RxApplet::ananAgcRx picks it).
    const auto ananBinauralRx = [this]() -> int {
        auto* s = activeSlice();
        if (!s || !m_radioModel.isAnanRadio())
            return -1;
        if (s->sliceId() == 6 || s->sliceId() == 7)
            return AetherSDR::anan::AnanUiState::kAgcSubUnit + (s->sliceId() - 6);
        int rx = AetherSDR::anan::AnanUiState::instance().rxForPan(s->panId());
        if (rx < 0 || rx > 3)
            rx = std::clamp(s->sliceId(), 0, 3);
        return rx;
    };
    reg("rx.binaural", "BIN (Binaural Audio)", "RX", P::Toggle, 0, 1,
        [this, ananBinauralRx](float v) {
            const int rx = ananBinauralRx();
            if (rx < 0 || rx > 1) {   // BIN exists on receivers 1 and 2 (setBinaural)
                showUnsupportedControlNotice();
                return;
            }
            AetherSDR::anan::AnanUiState::instance().setBinaural(rx, v > 0.5f);
        },
        [ananBinauralRx]() -> float {
            const int rx = ananBinauralRx();
            return rx >= 0 && rx <= 1 && AetherSDR::anan::AnanUiState::instance().binaural[rx] ? 1 : 0;
        });

    // ── ANAN fork build 883: what Thetis' MIDI (Midi2Cat) has and we lacked ──
    reg("rx.nb2Enable", "NB2 (Noise Blanker 2)", "RX", P::Toggle, 0, 1,
        [this](float v) {
            if (auto* s = activeSlice())
                s->setNbKind(v > 0.5f ? AetherSDR::NoiseBlankerKind::Advanced
                                      : AetherSDR::NoiseBlankerKind::Off);
        },
        [this]() -> float {
            auto* s = activeSlice();
            return s && s->nbKind() == AetherSDR::NoiseBlankerKind::Advanced ? 1 : 0;
        });
    reg("rx.nbLevel", "Noise Blanker Level", "RX", P::Slider, 0, 100,
        [this](float v) { if (auto* s = activeSlice()) s->setNbLevel(static_cast<int>(std::lround(v))); },
        [this]() -> float { auto* s = activeSlice(); return s ? s->nbLevel() : 0; });
    reg("rx.apfLevel", "APF Bandwidth", "RX", P::Slider, 0, 100,
        [this](float v) { if (auto* s = activeSlice()) s->setApfLevel(static_cast<int>(std::lround(v))); },
        [this]() -> float { auto* s = activeSlice(); return s ? s->apfLevel() : 0; });
    // Thetis "RX1 Auto AGC compensation": our Auto AGC (the noise-floor AGC,
    // the "A" button by AGC-T) of the active receiver; the flag and the RX
    // applet pick it up from AnanUiState within 250 ms.
    reg("rx.agcAuto", "AGC Auto", "RX", P::Toggle, 0, 1,
        [this, ananBinauralRx](float v) {
            const int rx = ananBinauralRx();
            if (rx < 0 || rx >= AetherSDR::anan::AnanUiState::kAgcUnits) {
                showUnsupportedControlNotice();
                return;
            }
            auto& ui = AetherSDR::anan::AnanUiState::instance();
            ui.setAgcAuto(rx, v > 0.5f, ui.agcNfOffsetDb[rx]);
        },
        [ananBinauralRx]() -> float {
            const int rx = ananBinauralRx();
            return rx >= 0 && rx < AetherSDR::anan::AnanUiState::kAgcUnits
                && AetherSDR::anan::AnanUiState::instance().agcAuto[rx] ? 1 : 0;
        });
    reg("rx.agcDown", "AGC Mode Down", "RX", P::Trigger, 0, 1,
        [this](float) {
            auto* s = activeSlice();
            if (!s)
                return;
            static const char* modes[] = {"off", "slow", "med", "fast"};   // as agc_cycle
            const QString cur = s->receiveAgcMode().toLower();
            int idx = 0;
            for (int i = 0; i < 4; ++i)
                if (cur == QLatin1String(modes[i])) { idx = i; break; }
            s->setAgcMode(QString::fromLatin1(modes[(idx + 3) % 4]));
        });
    // Filter knobs: a relative binding arrives in relativeAction; this is
    // the absolute fallback (centre 64), as the RIT knob.
    reg("rx.filterLowKnob", "Filter Low Knob", "Filter", P::Slider, 0, 127,
        [this](float v) { midiFilterKnobSteps(activeSlice(), MidiFilterKnob::Low, static_cast<int>(v) - 64); });
    reg("rx.filterHighKnob", "Filter High Knob", "Filter", P::Slider, 0, 127,
        [this](float v) { midiFilterKnobSteps(activeSlice(), MidiFilterKnob::High, static_cast<int>(v) - 64); });
    reg("rx.filterWidthKnob", "Filter Bandwidth Knob", "Filter", P::Slider, 0, 127,
        [this](float v) { midiFilterKnobSteps(activeSlice(), MidiFilterKnob::Width, static_cast<int>(v) - 64); });
    reg("rx.filterShiftKnob", "Filter Shift Knob", "Filter", P::Slider, 0, 127,
        [this](float v) { midiFilterKnobSteps(activeSlice(), MidiFilterKnob::Shift, static_cast<int>(v) - 64); });
    // Thetis "PreAmp Setting": the active panadapter's RF gain (ATT / LNA)
    // in the steps of the RF Gain Up / Down shortcuts.
    reg("rx.rfGainKnob", "RF Gain (ATT) Knob", "RX", P::Slider, 0, 127,
        [this](float v) {
            const int steps = static_cast<int>(v) - 64;
            if (auto* a = m_shortcutManager.action(steps > 0 ? "rf_gain_up" : "rf_gain_down")) {
                for (int i = 0; i < std::abs(steps) && a->handler; ++i)
                    a->handler();
            }
        });
    reg("rx.zeroBeat", "Zero Beat (CW)", "RX", P::Trigger, 0, 1,
        [this](float) {
            auto* s = activeSlice();
            auto* sw = s ? spectrumForSlice(s) : nullptr;
            if (auto* vfo = sw ? sw->vfoWidget(s->sliceId()) : nullptr)
                emit vfo->zeroBeatRequested();   // as the flag's ZB button
        });
    reg("global.tuneUp100khz", "Tune Up 100 kHz", "Frequency", P::Trigger, 0, 1,
        [this](float) {
            auto* s = activeSlice();
            if (!s || !m_radioModel.isConnected())
                return;
            if (s->isLocked()) {
                s->notifyTuneBlockedByLock();
                return;
            }
            applyTuneRequest(s, s->frequency() + 0.1, TuneIntent::IncrementalTune, "midi-100khz");
        });
    reg("global.tuneDown100khz", "Tune Down 100 kHz", "Frequency", P::Trigger, 0, 1,
        [this](float) {
            auto* s = activeSlice();
            if (!s || !m_radioModel.isConnected())
                return;
            if (s->isLocked()) {
                s->notifyTuneBlockedByLock();
                return;
            }
            applyTuneRequest(s, s->frequency() - 0.1, TuneIntent::IncrementalTune, "midi-100khz");
        });
    reg("global.cycleTxSlice", "Toggle TX VFO (Cycle TX Slice)", "Slice", P::Trigger, 0, 1,
        [this](float) {
            if (auto* a = m_shortcutManager.action("cycle_tx_slice"); a && a->handler)
                a->handler();
        });
    // ANAN fork build 1227 (operator, 30.12: "Split ON -- on a press the
    // transmit goes to the other open receivers: first the active receiver's
    // sub receiver, then the second receiver, then its sub, then receivers 3
    // and 4 in that order; with no other receiver nothing happens"). The
    // order A, A', B, B', C, D (slices 0, 6, 1, 7, 2, 3), from the receiver
    // that transmits now to the next open one, round to the start.
    reg("global.splitOnNext", "Split ON (TX to the next receiver)", "Slice", P::Trigger, 0, 1,
        [this](float) {
            static constexpr int kOrder[] = {0, 6, 1, 7, 2, 3};
            constexpr int kN = static_cast<int>(sizeof(kOrder) / sizeof(kOrder[0]));
            // The transmitting one: a sub receiver first (its owner keeps
            // the transmit flag of the radio while the sub transmits).
            int cur = -1;
            for (int id : {6, 7, 0, 1, 2, 3}) {
                SliceModel* sl = m_radioModel.slice(id);
                if (sl && sl->isTxSlice()) { cur = id; break; }
            }
            int at = kN - 1;   // none transmits: start at A
            for (int i = 0; i < kN; ++i) {
                if (kOrder[i] == cur) { at = i; break; }
            }
            for (int step = 1; step < kN; ++step) {
                const int id = kOrder[(at + step) % kN];
                if (id == cur)
                    continue;
                if (SliceModel* next = m_radioModel.slice(id)) {
                    qInfo() << "MIDI Split ON: transmit from slice" << cur << "to slice" << id;
                    next->setTxSlice(true);
                    return;
                }
            }
            // No other receiver open: nothing to do.
        });
    // Build 1228 (operator, 30.12: "and Split OFF -- the transmit comes back,
    // to the active receiver I think"): back to the active receiver -- its
    // main one when the active one is a sub receiver (A for A', B for B'),
    // so transmit and receive are on the same VFO again.
    reg("global.splitOff", "Split OFF (TX to the active receiver)", "Slice", P::Trigger, 0, 1,
        [this](float) {
            SliceModel* a = activeSlice();
            if (!a)
                return;
            int id = a->sliceId();
            if (id == 6 || id == 7)
                id -= 6;
            SliceModel* target = m_radioModel.slice(id);
            if (!target)
                return;
            SliceModel* sub = (id == 0 || id == 1) ? m_radioModel.slice(6 + id) : nullptr;
            if (target->isTxSlice() && !(sub && sub->isTxSlice()))
                return;   // already there
            qInfo() << "MIDI Split OFF: transmit back to slice" << id;
            target->setTxSlice(true);
        });
    reg("tx.procLevel", "Speech Processor Level", "Phone/CW", P::Slider, 0, 100,
        [this](float v) {
            auto& tx = m_radioModel.transmitModel();
            const int maxLevel = std::max(1, tx.speechProcessorLevelMaximum());
            tx.setSpeechProcessorLevel(std::clamp(static_cast<int>(std::lround(v * maxLevel / 100.0f)), 0, maxLevel));
        },
        [this]() -> float {
            const auto& tx = m_radioModel.transmitModel();
            const int maxLevel = std::max(1, tx.speechProcessorLevelMaximum());
            return 100.0f * tx.speechProcessorLevel() / maxLevel;
        });
    reg("cw.breakIn", "CW Break-In", "Phone/CW", P::Toggle, 0, 1,
        [this](float v) {
            if (m_radioModel.isConnected())
                m_radioModel.transmitModel().setCwBreakIn(v > 0.5f);
        },
        [this]() -> float { return m_radioModel.transmitModel().cwBreakIn() ? 1 : 0; });
    reg("tx.psEnable", "PureSignal On/Off", "TX", P::Toggle, 0, 1,
        [this](float v) {
            auto* applet = m_appletPanel ? m_appletPanel->psApplet() : nullptr;
            auto* ps = applet ? applet->pureSignal() : nullptr;
            if (!ps) {
                showUnsupportedControlNotice();
                return;
            }
            ps->setEnabled(v > 0.5f);   // the PS applet follows on its refresh
        },
        [this]() -> float {
            auto* applet = m_appletPanel ? m_appletPanel->psApplet() : nullptr;
            auto* ps = applet ? applet->pureSignal() : nullptr;
            return ps && ps->settings().enabled ? 1 : 0;
        });
    // CWX macros F1 ... F12 and Stop, as the CWX panel's keys (the same gate
    // as the hardware-button CwxF actions above).
    for (int i = 1; i <= 12; ++i) {
        const QByteArray id = QByteArray("cwx.macro") + QByteArray::number(i);
        const QByteArray name = QByteArray("CWX Macro F") + QByteArray::number(i);
        reg(id.constData(), name.constData(), "Phone/CW", P::Trigger, 0, 1,
            [this, i](float) {
                if (!m_radioModel.hasRadioSideCwKeyer() || !m_radioModel.hasCwTextStoredMacros()) {
                    showUnsupportedControlNotice();
                    return;
                }
                m_radioModel.cwxModel().sendMacro(i);
            });
    }
    reg("cwx.stop", "CWX Stop", "Phone/CW", P::Trigger, 0, 1,
        [this](float) { m_radioModel.cwxModel().clearBuffer(); });

    // ── ANAN fork build 884 (operator's choice from Thetis' list) ─────────
    // VFO A>B / B>A / Swap: frequency, mode and filter between receivers A
    // and B (slices 0 / 1), as Thetis' VFO A / B.
    auto copyVfo = [this](SliceModel* from, SliceModel* to) {
        if (!from || !to || from == to) {
            showUnsupportedControlNotice();
            return;
        }
        if (to->isLocked()) {
            to->notifyTuneBlockedByLock();
            return;
        }
        const double mhz = from->frequency();
        const QString mode = from->mode();
        const int lo = from->filterLow();
        const int hi = from->filterHigh();
        if (to->mode() != mode)
            to->setMode(mode);
        if (to->filterLow() != lo || to->filterHigh() != hi)
            to->setFilterWidth(lo, hi);
        applyTuneRequest(to, mhz, TuneIntent::AbsoluteJump, "midi-vfo-copy");
    };
    reg("global.vfoAtoB", "VFO A > B", "Slice", P::Trigger, 0, 1,
        [this, copyVfo](float) { copyVfo(m_radioModel.slice(0), m_radioModel.slice(1)); });
    reg("global.vfoBtoA", "VFO B > A", "Slice", P::Trigger, 0, 1,
        [this, copyVfo](float) { copyVfo(m_radioModel.slice(1), m_radioModel.slice(0)); });
    reg("global.vfoSwap", "VFO Swap (A <> B)", "Slice", P::Trigger, 0, 1,
        [this](float) {
            SliceModel* a = m_radioModel.slice(0);
            SliceModel* b = m_radioModel.slice(1);
            if (!a || !b) {
                showUnsupportedControlNotice();
                return;
            }
            if (a->isLocked() || b->isLocked()) {
                (a->isLocked() ? a : b)->notifyTuneBlockedByLock();
                return;
            }
            const double aMhz = a->frequency(), bMhz = b->frequency();
            const QString aMode = a->mode(), bMode = b->mode();
            const int aLo = a->filterLow(), aHi = a->filterHigh();
            const int bLo = b->filterLow(), bHi = b->filterHigh();
            if (aMode != bMode) {
                a->setMode(bMode);
                b->setMode(aMode);
            }
            if (aLo != bLo || aHi != bHi) {
                a->setFilterWidth(bLo, bHi);
                b->setFilterWidth(aLo, aHi);
            }
            applyTuneRequest(a, bMhz, TuneIntent::AbsoluteJump, "midi-vfo-swap");
            applyTuneRequest(b, aMhz, TuneIntent::AbsoluteJump, "midi-vfo-swap");
        });
    // Quick Mode Save / Restore: the active receiver's frequency, mode and
    // filter, one memory, kept across restarts ("AnanMidiQuickSave").
    reg("global.quickSave", "Quick Mode Save", "Slice", P::Trigger, 0, 1,
        [this](float) {
            auto* s = activeSlice();
            if (!s)
                return;
            AppSettings::instance().setValue(QStringLiteral("AnanMidiQuickSave"),
                QStringLiteral("%1;%2;%3;%4").arg(s->frequency(), 0, 'f', 6).arg(s->mode())
                    .arg(s->filterLow()).arg(s->filterHigh()));
            AppSettings::instance().save();
        });
    reg("global.quickRestore", "Quick Mode Restore", "Slice", P::Trigger, 0, 1,
        [this](float) {
            auto* s = activeSlice();
            const QStringList f = AppSettings::instance()
                .value(QStringLiteral("AnanMidiQuickSave")).toString().split(QLatin1Char(';'));
            if (!s || f.size() != 4)
                return;
            bool ok = false;
            const double mhz = f[0].toDouble(&ok);
            if (!ok || mhz <= 0.0)
                return;
            if (s->isLocked()) {
                s->notifyTuneBlockedByLock();
                return;
            }
            if (!f[1].isEmpty() && s->mode() != f[1])
                s->setMode(f[1]);
            bool okLo = false, okHi = false;
            const int lo = f[2].toInt(&okLo);
            const int hi = f[3].toInt(&okHi);
            if (okLo && okHi && hi > lo)
                s->setFilterWidth(lo, hi);
            applyTuneRequest(s, mhz, TuneIntent::AbsoluteJump, "midi-quick-restore");
        });
    // Pan Center: the active receiver's panadapter centred on its frequency.
    reg("global.panCenter", "Pan Center", "Display", P::Trigger, 0, 1,
        [this](float) {
            auto* s = activeSlice();
            if (s && !s->panId().isEmpty())
                m_radioModel.requestPanCenter(s->panId(), s->frequency());
        });
    // Sub receiver volume (Thetis "Ratio Main Sub Rx"): A' for receiver A,
    // B' for B, or the active sub receiver itself.
    const auto subOfActive = [this]() -> SliceModel* {
        auto* s = activeSlice();
        if (!s)
            return nullptr;
        if (s->sliceId() == 6 || s->sliceId() == 7)
            return s;
        if (s->sliceId() == 0 || s->sliceId() == 1)
            return m_radioModel.slice(6 + s->sliceId());
        return nullptr;
    };
    reg("rx.subVolume", "Sub RX Volume (A' / B')", "RX", P::Slider, 0, 200,
        [this, subOfActive](float v) {
            if (auto* sub = subOfActive()) {
                AetherSDR::SplitAudioOperatorEdit op;   // as rx.afGain
                sub->setAudioGain(v);
            } else {
                showUnsupportedControlNotice();
            }
        },
        [subOfActive]() -> float { auto* sub = subOfActive(); return sub ? sub->audioGain() : 0; });
    // ANAN fork build 1226 (operator, 30.12): the sub receiver of the active
    // receiver (A' for A, B' for B; the active one may be the sub itself) on
    // and off -- the panadapter's SubRX button, keeping what the sub receiver
    // had for its next time as that button does (RecallSnapshot::pendingSub).
    auto subOwnerOfActive = [this]() -> int {
        auto* s = activeSlice();
        if (!s)
            return -1;
        const int id = s->sliceId();
        if (id == 0 || id == 1)
            return id;
        if (id == 6 || id == 7)
            return id - 6;
        return -1;
    };
    reg("rx.subRxToggle", "Sub RX on/off (active RX)", "RX", P::Toggle, 0, 1,
        [this, subOwnerOfActive](float v) {
            const int owner = subOwnerOfActive();
            if (owner < 0 || !m_radioModel.isConnected() || m_radioModel.usesFlexCommandPlane()) {
                showUnsupportedControlNotice();
                return;
            }
            SliceModel* sub = m_radioModel.slice(6 + owner);
            const bool on = v > 0.5f;
            if (on && !sub) {
                ananSetSplit(owner, true);
            } else if (!on && sub) {
                auto& p = RecallSnapshot::pendingSub(owner);
                p.freqMhz = sub->frequency();
                p.vol = static_cast<int>(sub->audioGain());
                p.pan = sub->audioPan();
                p.agcT = sub->agcThreshold();
                ananSetSplit(owner, false);
            }
        },
        [this, subOwnerOfActive]() -> float {
            const int owner = subOwnerOfActive();
            return owner >= 0 && m_radioModel.slice(6 + owner) ? 1 : 0;
        });
    // TX filter edges: a relative binding in relativeAction, else centre 64.
    reg("tx.filterLowKnob", "TX Filter Low Knob", "TX", P::Slider, 0, 127,
        [this](float v) { midiTxFilterKnobSteps(m_radioModel.transmitModel(), false, static_cast<int>(v) - 64); });
    reg("tx.filterHighKnob", "TX Filter High Knob", "TX", P::Slider, 0, 127,
        [this](float v) { midiTxFilterKnobSteps(m_radioModel.transmitModel(), true, static_cast<int>(v) - 64); });

    reg("rx.squelchEnable", "Squelch Enable", "RX", P::Toggle, 0, 1,
        [this](float v) {
            if (auto* s = activeSlice()) {
                s->setSquelch(v > 0.5f, s->receiveSquelchLevel());
            }
        },
        [this]() -> float {
            auto* s = activeSlice();
            return s && s->receiveSquelchOn() ? 1 : 0;
        });

    reg("rx.mute", "Audio Mute", "RX", P::Toggle, 0, 1,
        [this](float v) { m_audio->setMuted(v > 0.5f); },
        [this]() -> float { return m_audio->isMuted() ? 1 : 0; });

    reg("rx.tuneLock", "Tune Lock", "RX", P::Toggle, 0, 1,
        [this](float v) { if (auto* s = activeSlice()) s->setLocked(v > 0.5f); },
        [this]() -> float { auto* s = activeSlice(); return s && s->isLocked() ? 1 : 0; });

    reg("rx.centerLock", "Center Lock", "RX", P::Toggle, 0, 1,
        [this](float v) {
            if (SliceModel* slice = activeSlice()) {
                setCenterLockForSlice(slice, v > 0.5f);
            }
        },
        [this]() -> float {
            SliceModel* slice = activeSlice();
            return centerLockActiveForSlice(slice) ? 1 : 0;
        });

    reg("rx.ritEnable", "RIT Enable", "RX", P::Toggle, 0, 1,
        [this](float v) { if (auto* s = activeSlice()) s->setRit(v > 0.5f, s->ritFreq()); },
        [this]() -> float { auto* s = activeSlice(); return s && s->ritOn() ? 1 : 0; });

    reg("rx.xitEnable", "XIT Enable", "RX", P::Toggle, 0, 1,
        [this](float v) { if (auto* s = activeSlice()) s->setXit(v > 0.5f, s->xitFreq()); },
        [this]() -> float { auto* s = activeSlice(); return s && s->xitOn() ? 1 : 0; });

    // ANAN fork build 786 (operator, 26.11: "add a knob for RIT and a button
    // RIT = 0 to MIDI"), as Thetis has them: the knob moves the active
    // receiver's RIT offset by the flag's RIT step (10 Hz) per detent and
    // leaves RIT on / off as it is; RIT = 0 zeroes the offset, as the flag's
    // "0" does. The knob is endless (MidiControlManager::isVfoTuneKnob): a
    // relative binding arrives in the relativeAction handler; this setter is
    // the absolute fallback (centre 64).
    reg("rx.ritKnob", "RIT Knob", "RX", P::Slider, 0, 127,
        [this](float v) {
            const int steps = static_cast<int>(v) - 64;
            if (steps != 0)
                midiRitKnobSteps(activeSlice(), steps);
        });
    reg("rx.ritZero", "RIT = 0", "RX", P::Trigger, 0, 1,
        [this](float) { if (auto* s = activeSlice()) s->setRit(s->ritOn(), 0); });
    // ANAN fork build 807 (operator, 26.11): the same knob and zero button
    // for XIT (the active receiver's XIT; on / off left as it is).
    reg("rx.xitKnob", "XIT Knob", "RX", P::Slider, 0, 127,
        [this](float v) {
            const int steps = static_cast<int>(v) - 64;
            if (steps != 0)
                midiXitKnobSteps(activeSlice(), steps);
        });
    reg("rx.xitZero", "XIT = 0", "RX", P::Trigger, 0, 1,
        [this](float) { if (auto* s = activeSlice()) s->setXit(s->xitOn(), 0); });

    reg("rx.nr2Enable", "NR2 (Spectral)", "RX", P::Toggle, 0, 1,
        [this](float v) {
            if (v > 0.5f) {
                enableNr2WithWisdom();
            } else {
                QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setNr2Enabled(false); });
            }
        },
        [this]() -> float { return m_audio->nr2Enabled() ? 1 : 0; });

    reg("rx.rn2Enable", "RN2 (RNNoise)", "RX", P::Toggle, 0, 1,
        [this](float v) { QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setRn2Enabled(v > 0.5f); }); },
        [this]() -> float { return m_audio->rn2Enabled() ? 1 : 0; });

    reg("rx.nr4Enable", "NR4 (Spectral Bleach)", "RX", P::Toggle, 0, 1,
        [this](float v) { QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setNr4Enabled(v > 0.5f); }); },
        [this]() -> float { return m_audio->nr4Enabled() ? 1 : 0; });

    reg("rx.dfnrEnable", "DFNR (DeepFilter)", "RX", P::Toggle, 0, 1,
        [this](float v) { QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setDfnrEnabled(v > 0.5f); }); },
        [this]() -> float { return m_audio->dfnrEnabled() ? 1 : 0; });

    reg("rx.stepUp", "Step Size Up", "RX", P::Trigger, 0, 1,
        [this](float) { if (auto* rx = m_appletPanel->rxApplet()) rx->cycleStepUp(); });

    reg("rx.stepDown", "Step Size Down", "RX", P::Trigger, 0, 1,
        [this](float) { if (auto* rx = m_appletPanel->rxApplet()) rx->cycleStepDown(); });

    // rx.tuneKnob: bind a relative MIDI knob for VFO tuning.
    // Set the binding to "relative" mode in MIDI Mapping dialog.
    // Steps are coalesced every 20ms, but each controller detent remains one
    // radio step to avoid jumpy jog-wheel behavior.
    // ANAN fork build 316 (operator, 12.11): two knobs, VFO A and VFO B.
    // With only one of them bound, it tunes the active VFO as before; with
    // both bound, each tunes its own VFO (slice A / slice B) whatever is
    // active. rx.tuneKnob keeps its id (VFO A) so saved bindings stay.
    reg("rx.tuneKnob", "VFO A Tune Knob", "RX", P::Slider, 0, 127,
        [this](float v) {
            // Absolute fallback (non-relative bindings): center=64
            auto* s = midiTuneKnobSlice(false);
            if (!s) return;
            int steps = static_cast<int>(v) - 64;
            if (steps == 0) return;
            if (s->isLocked()) {
                s->notifyTuneBlockedByLock();
                return;
            }
            int stepHz = spectrum() ? spectrum()->stepSize() : 100;
            double newMhz = s->frequency() + steps * stepHz / 1e6;
            applyTuneRequest(s, newMhz, TuneIntent::IncrementalTune, "midi-absolute");
        });
    reg("rx.tuneKnobB", "VFO B Tune Knob", "RX", P::Slider, 0, 127,
        [this](float v) {
            auto* s = midiTuneKnobSlice(true);
            if (!s) return;
            int steps = static_cast<int>(v) - 64;
            if (steps == 0) return;
            if (s->isLocked()) {
                s->notifyTuneBlockedByLock();
                return;
            }
            int stepHz = spectrum() ? spectrum()->stepSize() : 100;
            double newMhz = s->frequency() + steps * stepHz / 1e6;
            applyTuneRequest(s, newMhz, TuneIntent::IncrementalTune, "midi-absolute");
        });

    // ANAN fork build 476 (operator, 17.11): a knob for each further VFO --
    // A' and B' (the SPLIT VFOs of receivers 1 and 2), C and D. Each tunes
    // its own VFO whatever is active; a VFO that is not open is not tuned.
    {
        struct X { const char* id; const char* name; int slice; };
        static const X xs[] = {{"rx.tuneKnobA2", "VFO A\xE2\x80\xB2 Tune Knob", 6},
                               {"rx.tuneKnobB2", "VFO B\xE2\x80\xB2 Tune Knob", 7},
                               {"rx.tuneKnobC", "VFO C Tune Knob", 2},
                               {"rx.tuneKnobD", "VFO D Tune Knob", 3}};
        for (const X& x : xs) {
            const int sliceId = x.slice;
            reg(x.id, x.name, "RX", P::Slider, 0, 127,
                [this, sliceId](float v) {
                    auto* s = m_radioModel.slice(sliceId);
                    if (!s) return;
                    int steps = static_cast<int>(v) - 64;
                    if (steps == 0) return;
                    if (s->isLocked()) {
                        s->notifyTuneBlockedByLock();
                        return;
                    }
                    int stepHz = spectrum() ? spectrum()->stepSize() : 100;
                    double newMhz = s->frequency() + steps * stepHz / 1e6;
                    applyTuneRequest(s, newMhz, TuneIntent::IncrementalTune, "midi-absolute");
                });
        }
    }

    // ── TX ──────────────────────────────────────────────────────────────
    reg("tx.rfPower", "RF Power", "TX", P::Slider, 0, 100,
        [this](float v) { m_radioModel.transmitModel().setRfPower(static_cast<int>(v)); },
        [this]() -> float { return m_radioModel.transmitModel().rfPower(); });

    reg("tx.tunePower", "Tune Power", "TX", P::Slider, 0, 100,
        [this](float v) { m_radioModel.transmitModel().setTunePower(static_cast<int>(v)); },
        [this]() -> float { return m_radioModel.transmitModel().tunePower(); });

    reg("tx.mox", "MOX", "TX", P::Toggle, 0, 1,
        [this](float v) { m_radioModel.setTransmit(v > 0.5f); },
        [this]() -> float { return m_radioModel.transmitModel().isTransmitting() ? 1 : 0; });

    reg("tx.tune", "TUNE", "TX", P::Toggle, 0, 1,
        [this](float v) {
            if (v > 0.5f)
                m_radioModel.transmitModel().startTune();
            else
                m_radioModel.transmitModel().stopTune();
        },
        [this]() -> float { return m_radioModel.transmitModel().isTuning() ? 1 : 0; });

    reg("tx.atuStart", "ATU Start (TUNE)", "TX", P::Trigger, 0, 1,
        [this](float) { m_radioModel.transmitModel().atuStart(); });

    // ── Phone/CW ────────────────────────────────────────────────────────
    reg("phone.micLevel", "Mic Level", "Phone/CW", P::Slider, 0, 100,
        [this](float v) { m_radioModel.transmitModel().setMicLevel(static_cast<int>(v)); },
        [this]() -> float { return m_radioModel.transmitModel().micLevel(); });

    reg("phone.monGain", "Monitor Volume", "Phone/CW", P::Slider, 0, 100,
        [this](float v) { m_radioModel.transmitModel().setMonGainSb(static_cast<int>(v)); },
        [this]() -> float { return m_radioModel.transmitModel().monGainSb(); });

    reg("phone.procEnable", "Speech Processor", "Phone/CW", P::Toggle, 0, 1,
        [this](float v) { m_radioModel.transmitModel().setSpeechProcessorEnable(v > 0.5f); },
        [this]() -> float { return m_radioModel.transmitModel().speechProcessorEnable() ? 1 : 0; });

    // ANAN fork build 611 (operator, 22.11: "all of them may be removed
    // except ATU -- that is our Tune button in the TX applet"): DAX, VOX
    // enable / level, AM carrier and CW Break-In (QSK) are gone -- the ANAN
    // program has none of them. ATU Start keys TUNE (MidiTxDispatch.h).
    reg("phone.monEnable", "Monitor", "Phone/CW", P::Toggle, 0, 1,
        [this](float v) { m_radioModel.transmitModel().setSbMonitor(v > 0.5f); },
        [this]() -> float { return m_radioModel.transmitModel().sbMonitor() ? 1 : 0; });

    // Build 610 (operator, 22.11: "even what concerns the hardware keyer must
    // drive the CW applet's parameters"): on an ANAN the speed goes to the
    // CW applet (the radio keyer, 10..63 WPM) as well, and is read from it.
    reg("cw.speed", "CW Speed", "Phone/CW", P::Slider, 5, 100,
        [this](float v) {
            m_radioModel.transmitModel().setCwSpeed(static_cast<int>(v));
            if (CwApplet* cw = ananCwAppletForMidi())
                cw->setKeyerSpeed(static_cast<int>(v));
        },
        [this]() -> float {
            if (CwApplet* cw = ananCwAppletForMidi())
                return cw->keyerSpeed();
            return m_radioModel.transmitModel().cwSpeed();
        });

    // ANAN fork build 609: on an ANAN the CW applet's controls are the radio
    // keyer's (paddles on the radio); the TransmitModel ones belong to the
    // program's own keyer (MIDI paddles, keyboard, CWX), whose page is
    // hidden. MIDI sets both, and its toggles read the CW applet.
    reg("cw.delayMs", "CW Break-In Delay", "Phone/CW", P::Slider, 0, 2000,
        [this](float v) {
            m_radioModel.transmitModel().setCwDelay(static_cast<int>(v));
            if (CwApplet* cw = ananCwAppletForMidi())
                cw->setHangTimeMs(static_cast<int>(v));
        },
        [this]() -> float {
            if (CwApplet* cw = ananCwAppletForMidi())
                return cw->hangTimeMs();
            return m_radioModel.transmitModel().cwDelay();
        });

    // Build 610: on an ANAN the radio's side tone (CW applet level): off =
    // level 0, on = the level it had (AnanSideToneLevelLast, 50 %).
    reg("cw.sidetoneEnable", "CW Sidetone", "Phone/CW", P::Toggle, 0, 1,
        [this](float v) {
            const bool on = v > 0.5f;
            m_radioModel.transmitModel().setCwSidetone(on);
            if (CwApplet* cw = ananCwAppletForMidi()) {
                auto& st = AppSettings::instance();
                if (on) {
                    cw->setSideToneLevel(std::clamp(
                        st.value(QStringLiteral("AnanSideToneLevelLast"), 50).toInt(), 1, 99));
                } else {
                    if (cw->sideToneLevel() > 0) {
                        st.setValue(QStringLiteral("AnanSideToneLevelLast"), cw->sideToneLevel());
                        st.save();
                    }
                    cw->setSideToneLevel(0);
                }
            }
        },
        [this]() -> float {
            if (CwApplet* cw = ananCwAppletForMidi())
                return cw->sideToneLevel() > 0 ? 1 : 0;
            return m_radioModel.transmitModel().cwSidetone() ? 1 : 0;
        });

    reg("cw.iambicEnable", "CW Iambic", "Phone/CW", P::Toggle, 0, 1,
        [this](float v) {
            const bool on = v > 0.5f;
            m_radioModel.transmitModel().setCwIambic(on);
            if (CwApplet* cw = ananCwAppletForMidi()) {
                // Iambic: the A / B chosen for the program's keyer; off: straight key.
                cw->setKeyerMode(on ? (m_radioModel.transmitModel().cwIambicMode() ? 2 : 1) : 0);
            }
        },
        [this]() -> float {
            if (CwApplet* cw = ananCwAppletForMidi())
                return cw->keyerMode() != 0 ? 1 : 0;
            return m_radioModel.transmitModel().cwIambic() ? 1 : 0;
        });

    reg("cw.iambicMode", "CW Iambic Mode (0=A, 1=B)", "Phone/CW", P::Toggle, 0, 1,
        [this](float v) {
            const bool b = v > 0.5f;
            m_radioModel.transmitModel().setCwIambicMode(b ? 1 : 0);
            if (CwApplet* cw = ananCwAppletForMidi())
                cw->setKeyerMode(b ? 2 : 1);
        },
        [this]() -> float {
            if (CwApplet* cw = ananCwAppletForMidi())
                return cw->keyerMode() == 2 ? 1 : 0;
            return m_radioModel.transmitModel().cwIambicMode() ? 1 : 0;
        });

    reg("cw.swapPaddles", "CW Swap Paddles", "Phone/CW", P::Toggle, 0, 1,
        [this](float v) {
            m_radioModel.transmitModel().setCwSwapPaddles(v > 0.5f);
            if (CwApplet* cw = ananCwAppletForMidi())
                cw->setPaddleSwap(v > 0.5f);
        },
        [this]() -> float {
            if (CwApplet* cw = ananCwAppletForMidi())
                return cw->paddleSwap() ? 1 : 0;
            return m_radioModel.transmitModel().cwSwapPaddles() ? 1 : 0;
        });

    // `cw cwl_enabled` is Flex wire text; a radio without a command plane
    // expresses CWL as the slice MODE instead (HL2, Icom, sim). There the
    // optimistic cwlEnabled() flip is not merely dead: zero-beat reads it and
    // mirrors its correction (MainWindow_Wiring.cpp, #5213), so a MIDI press
    // would tune CWU the wrong way. Refuse before the flip, and say so.
    reg("cw.cwlEnable", "CWL Frequency Offset", "Phone/CW", P::Toggle, 0, 1,
        [this](float v) {
            // ANAN fork build 610: on an ANAN CWL is the slice mode -- the
            // toggle switches the selected receiver CW <-> CWL.
            if (m_radioModel.isConnected() && m_radioModel.isAnanRadio()) {
                SliceModel* s = activeSlice();
                if (!s)
                    return;
                const QString mode = s->mode().toUpper();
                if (mode != QLatin1String("CW") && mode != QLatin1String("CWU")
                    && mode != QLatin1String("CWL"))
                    return;   // only within CW
                const bool cwl = v > 0.5f;
                if (cwl != (mode == QLatin1String("CWL")))
                    s->setMode(cwl ? QStringLiteral("CWL") : QStringLiteral("CW"));
                return;
            }
            if (m_radioModel.isConnected() && !m_radioModel.hasCommandPlane()) {
                qCWarning(lcDevices) << "cw.cwlEnable refused: this radio takes CWL"
                                     << "as a slice mode, not an offset flag";
                showUnsupportedControlNotice();
                return;
            }
            m_radioModel.transmitModel().setCwlEnabled(v > 0.5f);
        },
        [this]() -> float {
            if (m_radioModel.isConnected() && m_radioModel.isAnanRadio()) {
                const SliceModel* s = activeSlice();
                return s && s->mode().toUpper() == QLatin1String("CWL") ? 1 : 0;
            }
            return m_radioModel.transmitModel().cwlEnabled() ? 1 : 0;
        });

    reg(kCwStraightKeyActionId, kCwStraightKeyActionName, "Phone/CW", P::Gate, 0, 1,
        [this](float v) {
            setCwStraightKeyState(v > 0.5f, QStringLiteral("midi:cwkey"),
                                  m_currentMidiTrace.traceId,
                                  m_currentMidiTrace.callbackMs);
        });

    // Iambic paddle: left and right are separate momentary actions.
    // When the local iambic keyer is running, paddle states feed into it
    // (drives sidetone with sub-5 ms latency, then forwards to radio).
    // Otherwise pass straight to the radio's RF iambic engine.
    reg(kCwLeftPaddleActionId, kCwLeftPaddleActionName, "Phone/CW", P::Gate, 0, 1,
        [this](float v) {
            setCwLeftPaddleState(v > 0.5f, QStringLiteral("midi:cwdit"),
                                 m_currentMidiTrace.traceId,
                                 m_currentMidiTrace.callbackMs);
        },
        [this]() -> float { return m_cwLeftPaddleActive ? 1.0f : 0.0f; });

    reg(kCwRightPaddleActionId, kCwRightPaddleActionName, "Phone/CW", P::Gate, 0, 1,
        [this](float v) {
            setCwRightPaddleState(v > 0.5f, QStringLiteral("midi:cwdah"),
                                  m_currentMidiTrace.traceId,
                                  m_currentMidiTrace.callbackMs);
        },
        [this]() -> float { return m_cwRightPaddleActive ? 1.0f : 0.0f; });

    reg("cw.ptt", "PTT (hold)", "Phone/CW", P::Gate, 0, 1,
        [this](float v) {
            const bool on = v > 0.5f;
            if (lcCw().isDebugEnabled()) {
                const quint64 now = cwTraceNowMs();
                qCDebug(lcCw).noquote().nospace()
                    << "CW MIDI ptt trace=" << m_currentMidiTrace.traceId
                    << " t=" << now << "ms"
                    << " sinceSourceMs=" << (m_currentMidiTrace.callbackMs
                        ? static_cast<qint64>(now - m_currentMidiTrace.callbackMs) : -1)
                    << " mox=" << on;
            }
            m_radioModel.setTransmit(on);
        });

    // ── EQ ──────────────────────────────────────────────────────────────
    reg("eq.txEnable", "TX EQ Enable", "EQ", P::Toggle, 0, 1,
        [this](float v) { m_radioModel.equalizerModel().setTxEnabled(v > 0.5f); },
        [this]() -> float { return m_radioModel.equalizerModel().txEnabled() ? 1 : 0; });

    reg("eq.rxEnable", "RX EQ Enable", "EQ", P::Toggle, 0, 1,
        [this](float v) { m_radioModel.equalizerModel().setRxEnabled(v > 0.5f); },
        [this]() -> float { return m_radioModel.equalizerModel().rxEnabled() ? 1 : 0; });

    {
        using B = EqualizerModel::Band;
        static const B bands[] = {B::B63, B::B125, B::B250, B::B500, B::B1k, B::B2k, B::B4k, B::B8k};
        static const int freqs[] = {63, 125, 250, 500, 1000, 2000, 4000, 8000};
        static const char* names[] = {"63 Hz", "125 Hz", "250 Hz", "500 Hz",
                                       "1 kHz", "2 kHz", "4 kHz", "8 kHz"};
        for (int i = 0; i < 8; ++i) {
            B band = bands[i];
            QString id = QString("eq.band%1").arg(freqs[i]);
            reg(id.toUtf8().constData(), names[i], "EQ", P::Slider, -10, 10,
                [this, band](float v) { m_radioModel.equalizerModel().setTxBand(band, static_cast<int>(v)); },
                [this, band]() -> float { return m_radioModel.equalizerModel().txBand(band); });
        }
    }

    // ── Global ──────────────────────────────────────────────────────────
    // The mixer verbs drive the RADIO's lineout/headphone hardware outputs, a
    // Flex command-plane feature, and on a Flex that is what these knobs keep
    // meaning. A connected radio with no command plane has no such mixer
    // (MixerControlAvailability.h): the Master knob takes the title bar's own
    // master-slider path when that radio's audio plays on this computer, and
    // otherwise -- and always for Headphone, a jack the radio does not have --
    // the knob refuses visibly through the one-shot notice, not with a debug
    // line only (M0, #5263). Disconnected, nothing is sent and nothing is said.
    reg("global.masterVolume", "Master Volume", "Global", P::Slider, 0, 100,
        [this](float v) {
            if (m_radioModel.hasCommandPlane()) {
                m_radioModel.requestRadioSetup({RadioSetupField::LineoutGain, static_cast<int>(v)});
                return;
            }
            if (!m_radioModel.isConnected()) {
                qCDebug(lcDevices) << "global.masterVolume ignored: no radio connected";
                return;
            }
            if (masterKnobDrivesLocalOutput(m_radioModel.isConnected(),
                                            m_radioModel.hasCommandPlane(),
                                            pcAudioEnabledSetting())) {
                const int pct = std::clamp(static_cast<int>(v), 0, 100);
                if (m_titleBar) m_titleBar->setMasterVolume(pct);
                applyMasterVolume(pct);
                return;
            }
            qCWarning(lcDevices) << "global.masterVolume refused: no radio mixer"
                                 << "and PC Audio is off";
            showUnsupportedControlNotice();
        },
        [this]() -> float {
            if (masterKnobDrivesLocalOutput(m_radioModel.isConnected(),
                                            m_radioModel.hasCommandPlane(),
                                            pcAudioEnabledSetting())) {
                return std::clamp(
                    m_radioModel.activeOutputVolumePercent(), 0, 100);
            }
            return m_radioModel.lineoutGain();
        });

    reg("global.hpVolume", "Headphone Volume", "Global", P::Slider, 0, 100,
        [this](float v) {
            // ANAN fork build 610: the radio's headphones / speaker are its
            // codec -- the title bar's "Codec" volume.
            if (m_radioModel.isConnected() && m_radioModel.isAnanRadio()) {
                if (m_titleBar)
                    m_titleBar->setCodecVolume(static_cast<int>(v));
                return;
            }
            if (!headphoneControlsAvailable(m_radioModel.isConnected(),
                                            m_radioModel.hasCommandPlane())) {
                qCWarning(lcDevices) << "global.hpVolume refused:"
                                     << "this radio has no headphone output";
                showUnsupportedControlNotice();
                return;
            }
            if (!m_radioModel.hasCommandPlane()) {
                qCDebug(lcDevices) << "global.hpVolume ignored:"
                                   << "radio mixer verbs need a Flex command plane";
                return;
            }
            m_radioModel.requestRadioSetup({RadioSetupField::HeadphoneGain, static_cast<int>(v)});
        },
        [this]() -> float {
            if (m_titleBar && m_radioModel.isConnected() && m_radioModel.isAnanRadio())
                return m_titleBar->codecVolume();
            return m_radioModel.headphoneGain();
        });

    reg("global.masterMute", "Master Mute", "Global", P::Toggle, 0, 1,
        [this](float v) { m_audio->setMuted(v > 0.5f); },
        [this]() -> float { return m_audio->isMuted() ? 1 : 0; });

    // ANAN fork build 1225 (operator, 30.12): "Mute" -- the title bar's mute
    // crosses for the PC audio AND the radio's codec, together. A press mutes
    // both; with both muted, it unmutes both.
    reg("global.muteAll", "Mute (PC Audio + Codec)", "Global", P::Toggle, 0, 1,
        [this](float v) {
            if (m_titleBar)
                m_titleBar->setAllMuted(v > 0.5f);
        },
        [this]() -> float { return m_titleBar && m_titleBar->allMuted() ? 1 : 0; });

    reg("global.txButton", "TX Button", "Global", P::Toggle, 0, 1,
        [this](float v) { m_radioModel.setTransmit(v > 0.5f); },
        [this]() -> float { return m_radioModel.transmitModel().isTransmitting() ? 1 : 0; });

#ifdef HAVE_RADE
    // RADE is a modem switched on a DIGU/DIGL slice, not a radio mode, so it
    // has no place in the mode triggers below (#6024). This calls the same
    // activateRADE()/deactivateRADE() the dropdown's RADE entry reaches, scoped
    // to the active slice: a press there while RADE runs on another slice moves
    // it (activateRADE() tears the old one down first) instead of stopping RADE
    // on a slice the operator is not looking at.
    reg("global.rade", "FDV Modem", "Global", P::Toggle, 0, 1,
        [this](float v) {
            auto* s = activeSlice();
            if (!s) { return; }
            if (v > 0.5f) {
                // Same pre-check as the FreeDV Reporter path: without DAX audio
                // activateRADE() declines with a modal, which a controller
                // press must not raise.
                // ANAN-100D port: without DAX, FDV runs locally (no modal).
                activateRADE(s->sliceId());
            } else if (s->sliceId() == m_radeSliceId) {
                deactivateRADE();
            }
        },
        [this]() -> float {
            const auto* s = activeSlice();
            return (s && s->sliceId() == m_radeSliceId) ? 1 : 0;
        });
#endif

    // Through the model, not sendCommand: the raw string only ever reached a
    // Flex, so this MIDI binding silently did nothing on any other radio.
    reg("global.tnfEnable", "TNF Global", "Global", P::Toggle, 0, 1,
        [this](float v) { m_radioModel.tnfModel().requestGlobalTnfEnabled(v > 0.5f); },
        [this]() -> float { return m_radioModel.tnfModel().globalEnabled() ? 1 : 0; });

    // Helper — reuse keyboard-shortcut handlers so MIDI bindings don't
    // duplicate any logic.  Each MIDI Trigger/Toggle that mirrors a
    // shortcut just looks up the action by id and fires its handler.
    auto fireShortcut = [this](const char* shortcutId) {
        if (auto* a = m_shortcutManager.action(shortcutId)) {
            if (a->handler) a->handler();
        }
    };

    // ── Mode triggers (mirror Mode/* keyboard shortcuts) ───────────────
    const QStringList modes = modeActionModes();
    for (const QString& m : modes) {
        const QString idShort = QString("mode_%1").arg(m.toLower());
        const QString idMidi  = QString("global.mode%1").arg(m);
        const QString name    = QString("Mode %1").arg(m);
        reg(idMidi.toUtf8().constData(),
            name.toUtf8().constData(),
            "Mode", P::Trigger, 0, 1,
            [fireShortcut, idShort](float) {
                fireShortcut(idShort.toUtf8().constData());
            });
    }

    // ── Band triggers (mirror Band/* keyboard shortcuts) ───────────────
    struct MidiBand { const char* idMidi; const char* idShort; const char* label; };
    static const MidiBand kMidiBands[] = {
        {"global.band160m","band_160m","Band 160m"},
        {"global.band80m", "band_80m", "Band 80m"},
        {"global.band60m", "band_60m", "Band 60m"},
        {"global.band40m", "band_40m", "Band 40m"},
        {"global.band30m", "band_30m", "Band 30m"},
        {"global.band20m", "band_20m", "Band 20m"},
        {"global.band17m", "band_17m", "Band 17m"},
        {"global.band15m", "band_15m", "Band 15m"},
        {"global.band12m", "band_12m", "Band 12m"},
        {"global.band10m", "band_10m", "Band 10m"},
        {"global.band6m",  "band_6m",  "Band 6m"},
        {"global.band2m",  "band_2m",  "Band 2m"},
    };
    for (const auto& b : kMidiBands) {
        reg(b.idMidi, b.label, "Band", P::Trigger, 0, 1,
            [fireShortcut, idShort = QString(b.idShort)](float) {
                fireShortcut(idShort.toUtf8().constData());
            });
    }

    // ── Band Up / Down (cycle through the band list above) ────────────
    // Replaces the earlier placeholders that only logged a debug line.
    static constexpr int kBandCount =
        static_cast<int>(sizeof(kMidiBands) / sizeof(MidiBand));
    auto cycleBand = [this, fireShortcut](int direction) {
        // Find the current band by matching the active slice's frequency
        // against canonical band centres.  If no slice or no match,
        // start at index 0 / -1 so the first cycle still does something.
        static const double freqs[kBandCount] = {
            1.900, 3.800, 5.357, 7.200, 10.125, 14.225,
            18.118, 21.300, 24.940, 28.400, 50.125, 146.000
        };
        int currentIdx = -1;
        if (auto* s = activeSlice()) {
            const double fMhz = s->frequency();
            double bestDelta = 1e9;
            for (int i = 0; i < kBandCount; ++i) {
                const double d = std::abs(fMhz - freqs[i]);
                if (d < bestDelta) { bestDelta = d; currentIdx = i; }
            }
        }
        const int next = ((currentIdx < 0 ? 0 : currentIdx) + direction
                          + kBandCount) % kBandCount;
        fireShortcut(kMidiBands[next].idShort);
    };
    reg("global.bandUp", "Band Up", "Global", P::Trigger, 0, 1,
        [cycleBand](float) { cycleBand(+1); });
    reg("global.bandDown", "Band Down", "Global", P::Trigger, 0, 1,
        [cycleBand](float) { cycleBand(-1); });

    // ── Mode Up / Down (cycle through the mode list above) ───────────
    auto cycleMode = [this, fireShortcut, modes](int direction) {
        auto* s = activeSlice();
        const QString next = nextCycledMode(modes, s ? s->mode() : QString(), direction,
                                            s ? s->modeList() : QStringList());
        if (next.isEmpty()) {
            return;
        }
        const QString idShort = QString("mode_%1").arg(next.toLower());
        fireShortcut(idShort.toUtf8().constData());
    };
    reg("global.modeUp", "Mode Up", "Global", P::Trigger, 0, 1,
        [cycleMode](float) { cycleMode(+1); });
    reg("global.modeDown", "Mode Down", "Global", P::Trigger, 0, 1,
        [cycleMode](float) { cycleMode(-1); });

    // ── Slice / display / filter / DSP triggers (mirror keyboard) ──────
    reg("global.splitToggle", "Split Toggle", "Slice", P::Trigger, 0, 1,
        [fireShortcut](float) { fireShortcut("split_toggle"); });
    reg("global.filterWiden", "Filter Widen", "Filter", P::Trigger, 0, 1,
        [fireShortcut](float) { fireShortcut("filter_widen"); });
    reg("global.filterNarrow", "Filter Narrow", "Filter", P::Trigger, 0, 1,
        [fireShortcut](float) { fireShortcut("filter_narrow"); });
    reg("global.tuneUp1mhz", "Tune Up 1 MHz", "Frequency", P::Trigger, 0, 1,
        [fireShortcut](float) { fireShortcut("tune_up_1mhz"); });
    reg("global.tuneDown1mhz", "Tune Down 1 MHz", "Frequency", P::Trigger, 0, 1,
        [fireShortcut](float) { fireShortcut("tune_down_1mhz"); });
    reg("global.bandZoom", "Band Zoom", "Display", P::Trigger, 0, 1,
        [fireShortcut](float) { fireShortcut("band_zoom"); });
    reg("global.segmentZoom", "Segment Zoom", "Display", P::Trigger, 0, 1,
        [fireShortcut](float) { fireShortcut("segment_zoom"); });
    reg("global.panZoomIn", "Panadapter Zoom In", "Display", P::Trigger, 0, 1,
        [fireShortcut](float) { fireShortcut("pan_zoom_in"); });
    reg("global.panZoomOut", "Panadapter Zoom Out", "Display", P::Trigger, 0, 1,
        [fireShortcut](float) { fireShortcut("pan_zoom_out"); });
    // ANAN fork build 839 (operator, 27.11: "the MIDI panadapter zoom knob is
    // broken, it only goes to the maximum"). There was no zoom knob: a knob
    // bound to Zoom In / Zoom Out (buttons) fires on every value of 64 and
    // up -- an encoder's one direction (or a pot's upper half) zooms in and
    // in, the other does nothing. Now an endless knob, decoded as the tuning
    // knobs are (MidiControlManager::isVfoTuneKnob): clockwise zooms in,
    // counter-clockwise out, by the rotary dials' factor per detent.
    reg("global.panZoomKnob", "Panadapter Zoom Knob", "Display", P::Slider, 0, 127,
        [this](float v) {
            const int steps = static_cast<int>(v) - 64;
            if (steps == 0)
                return;
            const double base = steps > 0 ? (1.0 / kRotaryPanZoomFactor) : kRotaryPanZoomFactor;
            zoomActivePanadapter(std::pow(base, std::abs(steps)));
        });
    reg("global.openMemories", "Open Memories", "Display", P::Trigger, 0, 1,
        [fireShortcut](float) { fireShortcut("open_memories"); });
    reg("global.nrCycle", "NR Cycle", "RX", P::Trigger, 0, 1,
        [fireShortcut](float) { fireShortcut("nr_cycle"); });
    reg("global.agcCycle", "AGC Cycle", "RX", P::Trigger, 0, 1,
        [fireShortcut](float) { fireShortcut("agc_cycle"); });
    reg("global.twoToneTune", "Two-Tone Tune", "TX", P::Trigger, 0, 1,
        [fireShortcut](float) { fireShortcut("two_tone_tune"); });

    reg("global.nextSlice", "Next Slice", "Global", P::Trigger, 0, 1,
        [this](float) {
            const auto& slices = m_radioModel.slices();
            if (slices.size() > 1) {
                int idx = 0;
                for (int i = 0; i < slices.size(); ++i) {
                    if (slices[i]->sliceId() == m_activeSliceId) { idx = i; break; }
                }
                setActiveSlice(slices[(idx + 1) % slices.size()]->sliceId());
            }
        });

    reg("global.prevSlice", "Previous Slice", "Global", P::Trigger, 0, 1,
        [this](float) {
            const auto& slices = m_radioModel.slices();
            if (slices.size() > 1) {
                int idx = 0;
                for (int i = 0; i < slices.size(); ++i) {
                    if (slices[i]->sliceId() == m_activeSliceId) { idx = i; break; }
                }
                int prev = (idx - 1 + slices.size()) % slices.size();
                setActiveSlice(slices[prev]->sliceId());
            }
        });

    // ── QSO Recorder ────────────────────────────────────────────────────
    // Mirror the exact dual routing used by the VFO ⏺/▶ buttons: the client
    // QsoRecorder when it is the recorder (recordsOnClient() — "Client" mode,
    // or "Radio" on a radio with no radio-side recorder), otherwise
    // SliceModel::setRecordOn / setPlayOn (radio-side).
    reg("global.qsoRecord", "QSO Record", "Global", P::Toggle, 0, 1,
        [this](float v) {
            const bool on = v > 0.5f;
            const bool clientSide = !m_qsoRecorder || m_qsoRecorder->recordsOnClientNow();
            if (clientSide) {
                if (on) m_qsoRecorder->startRecording();
                else    m_qsoRecorder->stopRecording();
            } else if (auto* s = activeSlice()) {
                s->setRecordOn(on);
            }
        },
        [this]() -> float {
            const bool clientSide = !m_qsoRecorder || m_qsoRecorder->recordsOnClientNow();
            if (clientSide)
                return (m_qsoRecorder && m_qsoRecorder->isRecording()) ? 1.0f : 0.0f;
            auto* s = activeSlice();
            return (s && s->recordOn()) ? 1.0f : 0.0f;
        });

    reg("global.qsoPlay", "QSO Playback", "Global", P::Toggle, 0, 1,
        [this](float v) {
            const bool on = v > 0.5f;
            const bool clientSide = !m_qsoRecorder || m_qsoRecorder->recordsOnClientNow();
            if (clientSide) {
                if (on) m_qsoRecorder->startPlayback();
                else    m_qsoRecorder->stopPlayback();
            } else if (auto* s = activeSlice()) {
                s->setPlayOn(on);
            }
        },
        [this]() -> float {
            const bool clientSide = !m_qsoRecorder || m_qsoRecorder->recordsOnClientNow();
            if (clientSide)
                return (m_qsoRecorder && m_qsoRecorder->isPlaying()) ? 1.0f : 0.0f;
            auto* s = activeSlice();
            return (s && s->playOn()) ? 1.0f : 0.0f;
        });
}
#endif

// ANAN fork build 609: see the declaration.
CwApplet* MainWindow::ananCwAppletForMidi()
{
    if (!m_appletPanel || !m_radioModel.isConnected() || !m_radioModel.isAnanRadio())
        return nullptr;
    return m_appletPanel->cwApplet();
}

// ─── One-shot controller wiring (#3351 Phase 2a) ────────────────────────────
//
// Extracted verbatim from the constructor: the external-controllers worker
// thread (#502), FlexControl / MIDI / HID manager construction and signal
// routing, and the RC-28 deferred press/hold logic (#3323).

void MainWindow::setupCtr2Proxy()
{
    // The relay targets the radio AetherSDR is connected to. The model only
    // receives this; it captures the destination at Start, so switching
    // radios here never retargets a running relay.
    m_ctr2ProxyModel = new Ctr2ProxyModel(this);
    const auto pushRadio = [this] {
        if (!m_radioModel.isConnected()) {
            m_ctr2ProxyModel->setAetherRadio({}, 0, {}, tr("Connect AetherSDR to a radio first"));
            return;
        }
        if (m_radioModel.isWan()) {
            m_ctr2ProxyModel->setAetherRadio(
                {}, 0, {}, tr("AetherSDR is connected through SmartLink; the CTR2 relay "
                              "needs a direct LAN or VPN connection to the radio"));
            return;
        }
        if (!m_radioModel.backendCapabilities().hasMultiClientSessions) {
            m_ctr2ProxyModel->setAetherRadio(
                {}, 0, {}, tr("This radio does not accept another client alongside AetherSDR"));
            return;
        }
        const QHostAddress address = m_radioModel.radioAddress();
        const quint16 port = m_radioModel.lastRadioInfo().port;
        QString label = m_radioModel.model();
        if (!m_radioModel.name().isEmpty() && m_radioModel.name() != label) {
            label += QStringLiteral(" \"%1\"").arg(m_radioModel.name());
        }
        label += QStringLiteral("  %1").arg(address.toString());
        m_ctr2ProxyModel->setAetherRadio(address, port, label.trimmed(), {});
    };
    connect(&m_radioModel, &RadioModel::connectionStateChanged, m_ctr2ProxyModel,
            [pushRadio](bool) { pushRadio(); });
    connect(&m_radioModel, &RadioModel::infoChanged, m_ctr2ProxyModel, pushRadio);
    pushRadio();
    // Controllers that negotiate it get the audio spectrum: the TX audio over
    // the TX filter while transmitting, else the RX audio over the active
    // slice's passband (in CW, centered on the pitch to show zero beat).
    new Ctr2AudioSpectrumFeeder(m_ctr2ProxyModel, m_audio, [this] {
        Ctr2AudioSpectrumFeeder::Source src;
        const TransmitModel& tx = m_radioModel.transmitModel();
        if (tx.isTransmitting()) {
            src.transmitting = true;
            src.filterLow = tx.txFilterLow();
            src.filterHigh = tx.txFilterHigh();
        } else if (const SliceModel* s = activeSlice()) {
            src.filterLow = s->filterLow();
            src.filterHigh = s->filterHigh();
            if (isCwMode(s->mode())) {
                src.cwPitch = tx.cwPitch();
            }
        }
        return src;
    }, this);
    // Controllers that negotiate it get the decoded CW, filtered as the CW
    // panel filters it (its sensitivity threshold); no panel, nothing shown.
    connect(&m_cwDecoder, &CwRxModel::textDecoded, m_ctr2ProxyModel,
            [this](const QString& text, float cost) {
        if (m_cwDecoderApplet && cost < m_cwDecoderApplet->cwCostThreshold()) {
            m_ctr2ProxyModel->sendCwText(text, cost);
        }
    });
}

void MainWindow::showCtr2Window()
{
    // The relay keeps running when the window closes; reopening shows it as
    // it is.
    if (!m_ctr2Window)
        m_ctr2Window = new FirmwareInstallDialog(m_ctr2ProxyModel, this);
    m_ctr2Window->show();
    m_ctr2Window->raise();
    m_ctr2Window->activateWindow();
}

void MainWindow::wireExternalControllers()
{
    setupCtr2Proxy();

    // ── External controllers run on a dedicated worker thread (#502) ────
    // FlexControl, SerialPort, and MIDI controllers are created on the
    // worker thread so their I/O (serial port, RtMidi callbacks, poll timers)
    // never competes with paintEvent. Signals auto-queue to main thread.
    m_extCtrlThread = new QThread(this);
    m_extCtrlThread->setObjectName("ExtControllers");

    // Shared FlexControl coalescing for the USB device and the virtual
    // FlexControl dialog. The timer stays on the main thread because it
    // reads the active slice and updates UI state.
    m_flexCoalesceTimer.setSingleShot(true);
    m_flexCoalesceTimer.setInterval(20);
    connect(&m_flexCoalesceTimer, &QTimer::timeout, this, [this]() {
        if (m_flexTargetMhz < 0.0) return;
        auto* s = activeSlice();
        if (!s) { m_flexTargetMhz = -1.0; return; }
        if (s->isLocked()) {
            s->notifyTuneBlockedByLock();
            // Drop queued tuning so unlock does not replay stale wheel input.
            m_flexTargetMhz = -1.0;
            return;
        }
        const double target = m_flexTargetMhz;
        applyTuneRequest(s, target, TuneIntent::IncrementalTune, "flexcontrol");
    });

#ifdef HAVE_SERIALPORT
    m_serialPort = new SerialPortController;  // no parent — moved to thread
    const TxCoordinator::Producer serialProducer = m_radioModel.registerTxProducer(m_serialPort);
    m_serialPort->setTxProducer(serialProducer);
    m_serialPort->moveToThread(m_extCtrlThread);
    m_flexControl = new FlexControlManager;
    const auto flexController = TxController::forNativeDevice(&m_radioModel, m_flexControl);
    m_flexControl->moveToThread(m_extCtrlThread);
    fenceDeviceDisconnect(m_flexControl, &FlexControlManager::connectionChanged, this, flexController);

    // Serial port signals (auto-queued from worker → main)
    connect(m_serialPort, &SerialPortController::txInputsCancelled, this, [this, serialProducer] {
        m_radioModel.abortTxProducerInputs(serialProducer, TransmitModel::PttSource::Mox);
    });
    connect(m_serialPort, &SerialPortController::externalPttChanged,
            this, [this](bool active, const TxCoordinator::Request& input) {
        // Build 852: with the radio's keyer on, the PTT line (pedal) is its
        // Dot line -- the radio's PTT in straight-key mode.
        if (m_radioModel.ananRadioKeyerOn() || (!active && m_serialRadioPtt)) {
            m_serialRadioPtt = active;
            pushSerialRadioCwLines();
            if (active)
                return;
        }
        // ANAN fork build 1111 (operator, 18.12, MMTTY over a virtual pair):
        // in DIGU / DIGL a MOX is refused ("You cannot transmit voice in
        // DIGU/DIGL mode"), so a program keying this line -- MMTTY's RTS for
        // its AFSK -- could not transmit. There the line keys as generated
        // audio (PttSource::Dax), as the CAT TX command does; voice modes keep
        // MOX. The release is source-independent.
        TransmitModel::PttSource source = TransmitModel::PttSource::Mox;
        if (const SliceModel* tx = m_radioModel.txSlice()) {
            const QString mode = tx->mode().toUpper();
            if (mode == QLatin1String("DIGU") || mode == QLatin1String("DIGL"))
                source = TransmitModel::PttSource::Dax;
        }
        (void)m_radioModel.setProducerTransmit(input, active, source);
    });
    connect(m_serialPort, &SerialPortController::cwKeyChanged,
            this, [this](bool down, const TxCoordinator::Request& input) {
        // ANAN fork build 851 (operator, 27.11: "an external key through the
        // COM port -- the Dash / Dot method, simply a connection to the
        // protocol's bits"): with the radio's keyer on, the key line is its
        // dot line; the keyer's mode (CW applet) makes it a straight key or
        // dots. A program keying a virtual COM port comes the same way.
        // Build 852: the key line is the Dash line (the radio's straight key).
        if (m_radioModel.ananRadioKeyerOn() || (!down && m_serialRadioKey)) {
            m_serialRadioKey = down;
            pushSerialRadioCwLines();
            if (down)
                return;
        }
        (void)m_radioModel.requestProducerCw(input, down, false, true, {}, QStringLiteral("serial:cwkey"));
    });
    connect(m_serialPort, &SerialPortController::cwPaddleChanged,
            this, [this](bool dit, bool dah, const TxCoordinator::Request& input,
                          const TxCoordinator::Request& straightKeyInput) {
        const bool held = dit || dah;
        // Build 851 (Thetis SetCWDot / SetCWDash): with the radio's keyer on,
        // the paddles go straight onto its dot / dash lines -- its mode,
        // speed, weight and swap (CW applet), not the program's keyer.
        if (m_radioModel.ananRadioKeyerOn()
            || (!held && (m_serialRadioDit || m_serialRadioDah))) {
            m_serialRadioDit = dit;
            m_serialRadioDah = dah;
            m_radioModel.setCwPaddleHeld(held || m_cwLeftPaddleActive || m_cwRightPaddleActive);
            pushSerialRadioCwLines();
            if (held)
                return;
        }
        if (held) {
            if (!input.valid()) {
                return;
            }
            m_serialCwPaddleInput = input;
        } else if (!input.sameRequest(m_serialCwPaddleInput)) {
            return;
        }
        m_serialCwPaddleHeld = held;
        m_lastCwPaddleTraceId.store(0, std::memory_order_relaxed);
        m_lastCwPaddleSourceMs.store(0, std::memory_order_relaxed);
        // When the local iambic keyer is running, feed it the raw paddle
        // state — it emits timed element edges AND drives the sidetone gate
        // directly. Otherwise the paddle acts as a straight key. The backend
        // decides whether those edges use a radio-side keyer or host IQ.
        // No CW while TUNE is active (#5422): drop the press before the
        // keyer starts; a release still flows. See pushCwPaddleState().
        m_radioModel.setCwPaddleHeld(held || m_cwLeftPaddleActive || m_cwRightPaddleActive);
        if ((dit || dah) && !m_radioModel.transmitModel().admitsCwKeyEdge(true)) {
            qCWarning(lcCw) << "CW paddle press refused: TUNE is active (#5422) source=serial";
            return;
        }
        if (m_iambicKeyer && m_iambicKeyer->isRunning()) {
            m_iambicKeyer->setPaddleState(dit, dah, input);
        } else {
            (void)m_radioModel.requestProducerCw(straightKeyInput, dit || dah, false, true, {},
                                                QStringLiteral("serial:paddle"));
        }
    });

    // FlexControl signals (auto-queued from worker → main)
    connect(m_flexControl, &FlexControlManager::tuneSteps,
            this, &MainWindow::handleFlexControlTuneSteps);

    connectDeviceInput(m_flexControl, &FlexControlManager::buttonPressed, this, flexController,
        [this](int button, int action, const std::shared_ptr<TxController>& controller) {
            handleFlexControlButton(button, action, controller);
        });
    connect(m_flexControl, &FlexControlManager::buttonPressed,
            this, [this](int button, int action) {
#ifdef HAVE_HIDAPI
        if (m_hidEncoder->isTMate2())
            noteTMate2Interaction();
#endif
        if (m_flexControlDialog)
            m_flexControlDialog->reflectButtonPress(button, action);
    });

    connect(m_flexControl, &FlexControlManager::connectionChanged,
            this, [this](bool connected) {
        m_flexControlConnected = connected;
        const QString port = connected && m_flexControl
            ? m_flexControl->portName()
            : QString();
        if (m_flexControlDialog)
            m_flexControlDialog->setPhysicalReady(connected, port);
        if (m_radioSetupDialog)
            m_radioSetupDialog->setFlexControlConnectionStatus(connected, port);
    });
#endif

#ifdef HAVE_MIDI
    m_midiControl = new MidiControlManager;
    const auto midiController = TxController::forNativeDevice(&m_radioModel, m_midiControl);
    m_midiControl->setTxInputCallbacks([midiController] { return midiController->captureRawInput(); },
                                      [midiController] { midiController->discardDeviceInputs(); });
    connect(m_midiControl, &MidiControlManager::portClosed, this,
            [midiController] { midiController->cleanupDeviceInputs(); });
    m_midiControl->moveToThread(m_extCtrlThread);
    m_midiTuneIdleTimer.setSingleShot(true);
    m_midiTuneIdleTimer.setInterval(250);
    connect(&m_midiTuneIdleTimer, &QTimer::timeout, this, [this] {
        m_midiTuneTargetMhz = -1.0;
    });
    m_midiTuneIdleTimerB.setSingleShot(true);   // build 316: VFO B's knob
    m_midiTuneIdleTimerB.setInterval(250);
    connect(&m_midiTuneIdleTimerB, &QTimer::timeout, this, [this] {
        m_midiTuneTargetMhzB = -1.0;
    });

    for (int i = 0; i < 4; ++i) {   // build 476: VFO A', B', C, D knobs
        m_midiTuneIdleTimerX[i].setSingleShot(true);
        m_midiTuneIdleTimerX[i].setInterval(250);
        connect(&m_midiTuneIdleTimerX[i], &QTimer::timeout, this, [this, i] {
            m_midiTuneTargetMhzX[i] = -1.0;
        });
    }

    // Register MIDI params — setters/getters stored on MainWindow for
    // main-thread dispatch. Param metadata still registered on the manager.
    registerMidiParams();

    // MIDI paramActionTrace signal: dispatches setter on main thread (#502)
    // and carries timing metadata for CW/netCW diagnostics.
    connect(m_midiControl, &MidiControlManager::paramActionTrace,
            this, [this, midiController](const QString& paramId, float scaledValue,
                         quint64 traceId, quint64 midiCallbackMs,
                         quint64 midiDispatchMs, const TxCoordinator::Request& rawInput) {
        const auto controller = TxController::captureInputScope(midiController, rawInput);
        if (dispatchScopedMidiTx(paramId, scaledValue, controller)) { return; }
        auto it = m_midiSetters.find(paramId);
        if (it == m_midiSetters.end()) return;
        const quint64 mainMs = cwTraceNowMs();
        if (isCwMomentaryActionId(paramId) && lcCw().isDebugEnabled()) {
            qCDebug(lcCw).noquote().nospace()
                << "CW MIDI main trace=" << traceId
                << " t=" << mainMs << "ms"
                << " param=" << paramId
                << " callbackToMainMs=" << static_cast<qint64>(mainMs - midiCallbackMs)
                << " dispatchToMainMs=" << static_cast<qint64>(mainMs - midiDispatchMs)
                << " scaled=" << QString::number(scaledValue, 'f', 3);
        }
        m_currentMidiTrace = {paramId, traceId, midiCallbackMs, midiDispatchMs};
        if (scaledValue == -1.0f) {
            // Toggle sentinel: read getter, flip, call setter
            auto git = m_midiGetters.find(paramId);
            float cur = (git != m_midiGetters.end() && *git) ? (*git)() : 0.0f;
            it.value()(cur > 0.5f ? 0.0f : 1.0f);
        } else {
            it.value()(scaledValue);
        }
        m_currentMidiTrace = {};
    });

    // MIDI relativeAction signal: coalesced step-based tuning. VFO tune knob
    // steps are exact detents; controller-side jog speed is not multiplied here.
    // ANAN fork build 639 (operator, 23.11: "a user with a 400-pulse encoder
    // and a small step tunes very fast in Center Lock and the panadapter still
    // jerks -- we hit the processing limit; decimate the pulses and send, at
    // a relaxed pace, the sum, so the program sees an unhurried tuning in a
    // large step"). Thetis divides MIDI messages by a fixed "messages per
    // tune step"; MicronSDR's valcoder gets the clicks summed by its source.
    // Here, in Center Lock only: the knob's target keeps every detent, but
    // the tune itself (radio, audio, panadapter recentre and glide) goes out
    // at most once per kCenterLockTuneMinMs -- the first one after a pause at
    // once, the rest summed; the glide then runs at that pace without a stop.
    struct CenterLockTuneCap {
        QTimer* timer = nullptr;
        QHash<QString, qint64> lastSentMs;           // knob -> last tune sent
        QHash<QString, QPointer<SliceModel>> slice;  // knob -> slice pending
        QHash<QString, double> pendingMhz;           // knob -> target pending
    };
    static constexpr qint64 kCenterLockTuneMinMs = 100;
    auto cap = std::make_shared<CenterLockTuneCap>();
    cap->timer = new QTimer(this);
    cap->timer->setSingleShot(true);
    connect(cap->timer, &QTimer::timeout, this, [this, cap] {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        qint64 nextMs = -1;
        const QStringList knobs = cap->pendingMhz.keys();
        for (const QString& knob : knobs) {
            const qint64 dueMs = cap->lastSentMs.value(knob, 0) + kCenterLockTuneMinMs;
            if (now + 2 < dueMs) {
                nextMs = nextMs < 0 ? dueMs - now : std::min(nextMs, dueMs - now);
                continue;
            }
            const double mhz = cap->pendingMhz.take(knob);
            SliceModel* s = cap->slice.take(knob).data();
            cap->lastSentMs[knob] = now;
            if (!s || s->isLocked())
                continue;
            pushSliceFrequencyToOverlays(s, mhz);
            applyTuneRequest(s, mhz, TuneIntent::IncrementalTune, "midi-relative");
        }
        if (nextMs >= 0)
            cap->timer->start(static_cast<int>(nextMs));
    });

    connect(m_midiControl, &MidiControlManager::relativeAction,
            this, [this, cap](const QString& paramId, int steps) {
        if (paramId == QLatin1String("rx.ritKnob")) {   // build 786
            midiRitKnobSteps(activeSlice(), steps);
            return;
        }
        if (paramId == QLatin1String("rx.xitKnob")) {   // build 807
            midiXitKnobSteps(activeSlice(), steps);
            return;
        }
        // Build 883: the filter knobs and the RF gain knob.
        if (paramId == QLatin1String("rx.filterLowKnob")) {
            midiFilterKnobSteps(activeSlice(), MidiFilterKnob::Low, steps);
            return;
        }
        if (paramId == QLatin1String("rx.filterHighKnob")) {
            midiFilterKnobSteps(activeSlice(), MidiFilterKnob::High, steps);
            return;
        }
        if (paramId == QLatin1String("rx.filterWidthKnob")) {
            midiFilterKnobSteps(activeSlice(), MidiFilterKnob::Width, steps);
            return;
        }
        if (paramId == QLatin1String("rx.filterShiftKnob")) {
            midiFilterKnobSteps(activeSlice(), MidiFilterKnob::Shift, steps);
            return;
        }
        if (paramId == QLatin1String("tx.filterLowKnob")) {   // build 884
            midiTxFilterKnobSteps(m_radioModel.transmitModel(), false, steps);
            return;
        }
        if (paramId == QLatin1String("tx.filterHighKnob")) {
            midiTxFilterKnobSteps(m_radioModel.transmitModel(), true, steps);
            return;
        }
        if (paramId == QLatin1String("rx.rfGainKnob")) {
            if (auto* a = m_shortcutManager.action(steps > 0 ? "rf_gain_up" : "rf_gain_down")) {
                for (int i = 0; i < std::abs(steps) && a->handler; ++i)
                    a->handler();
            }
            return;
        }
        if (paramId == QLatin1String("global.panZoomKnob")) {   // build 839
            const double base = steps > 0 ? (1.0 / kRotaryPanZoomFactor) : kRotaryPanZoomFactor;
            zoomActivePanadapter(std::pow(base, std::abs(steps)));
            return;
        }
        // Build 476: the knobs of VFO A', B', C, D -- fixed slices.
        int knobX = -1;
        int knobXSlice = -1;
        if (paramId == "rx.tuneKnobA2") { knobX = 0; knobXSlice = 6; }
        else if (paramId == "rx.tuneKnobB2") { knobX = 1; knobXSlice = 7; }
        else if (paramId == "rx.tuneKnobC") { knobX = 2; knobXSlice = 2; }
        else if (paramId == "rx.tuneKnobD") { knobX = 3; knobXSlice = 3; }
        if (paramId == "rx.tuneKnob" || paramId == "rx.tuneKnobB" || knobX >= 0) {
            // Build 316: each knob its slice (midiTuneKnobSlice) and its own
            // in-flight target.
            const bool knobB = paramId == "rx.tuneKnobB";
            double& tuneTargetMhz = knobX >= 0 ? m_midiTuneTargetMhzX[knobX]
                                  : knobB ? m_midiTuneTargetMhzB : m_midiTuneTargetMhz;
            QTimer& tuneIdleTimer = knobX >= 0 ? m_midiTuneIdleTimerX[knobX]
                                  : knobB ? m_midiTuneIdleTimerB : m_midiTuneIdleTimer;
            auto* s = knobX >= 0 ? m_radioModel.slice(knobXSlice) : midiTuneKnobSlice(knobB);
            if (!s) {
                tuneTargetMhz = -1.0;
                tuneIdleTimer.stop();
                return;
            }
            if (s->isLocked()) {
                s->notifyTuneBlockedByLock();
                tuneTargetMhz = -1.0;
                tuneIdleTimer.stop();
                return;
            }
            // Prefer spectrum widget's step (updates immediately on UI change,
            // consistent with keyboard and HID encoder tuning paths).
            int stepHz = (spectrum() && spectrum()->stepSize() > 0)
                         ? spectrum()->stepSize() : s->stepHz();
            if (stepHz <= 0) return;
            // Keep an in-flight target while the wheel is moving.  Radio
            // RF_frequency echoes can lag behind command sends; using the echo
            // as the next base makes rapid MIDI tuning jump backward/forward.
            if (tuneTargetMhz < 0.0
                || (!tuneIdleTimer.isActive()
                    && std::abs(tuneTargetMhz - s->frequency()) > 0.001)) {
                const long long curHz =
                    static_cast<long long>(std::round(s->frequency() * 1e6));
                const long long snapped =
                    ((curHz + stepHz / 2) / stepHz) * stepHz;
                tuneTargetMhz = snapped / 1e6;
            }
            tuneTargetMhz += steps * stepHz / 1e6;
            const double targetMhz = tuneTargetMhz;   // applyTuneRequest may reset it
            tuneIdleTimer.start();
            // Build 643 (operator, 23.11: "dragging the panorama under Center
            // Lock is smooth at any speed -- do the knob exactly the same
            // way"): under Center Lock the knob drives the view as a pan drag
            // (SpectrumWidget::knobPanDragTo); the drag tunes the locked
            // receiver with the view ("anan.lockdrag", every 33 ms).
            if (centerLockActiveForSlice(s)) {
                if (SpectrumWidget* sw = spectrumForSlice(s)) {
                    double viewMhz = targetMhz;
                    if (m_tciIqCenterLockPans.contains(s->panId()))   // the lock centres the passband
                        viewMhz += (s->filterLow() + s->filterHigh()) / 2.0e6;
                    if (sw->knobPanDragTo(viewMhz))
                        return;
                }
            }
            // Build 639: Center Lock -- at most one tune per kCenterLockTuneMinMs.
            // Build 640 (operator, 23.11: "without Center Lock the filter
            // reaches the edge and it all works the same way"): also when the
            // panadapter follows the VFO and the target is within 10 % of the
            // width from an edge (the follow triggers at 2 % + the flag) or
            // outside the view -- then each tune moves the panadapter too.
            bool panMoves = centerLockActiveForSlice(s);
            if (!panMoves && panFollowEnabled()) {
                if (SpectrumWidget* sw = spectrumForSlice(s)) {
                    const double halfBw = sw->bandwidthMhz() / 2.0;
                    panMoves = halfBw > 0.0 && std::abs(targetMhz - sw->centerMhz()) > halfBw * 0.8;
                }
            }
            if (panMoves) {
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                const qint64 dueMs = cap->lastSentMs.value(paramId, 0) + kCenterLockTuneMinMs;
                if (now < dueMs || cap->pendingMhz.contains(paramId)) {
                    cap->pendingMhz[paramId] = targetMhz;
                    cap->slice[paramId] = s;
                    if (!cap->timer->isActive())
                        cap->timer->start(static_cast<int>(std::max<qint64>(1, dueMs - now)));
                    return;
                }
                cap->lastSentMs[paramId] = now;
            }
            pushSliceFrequencyToOverlays(s, targetMhz);
            applyTuneRequest(s, targetMhz, TuneIntent::IncrementalTune,
                             "midi-relative");
        }
    });

    MidiSettings::instance().load();
    auto savedBindings = MidiSettings::instance().loadBindings();
    for (const auto& b : savedBindings)
        m_midiControl->addBinding(b);
#endif

#ifdef HAVE_HIDAPI
    m_hidEncoder = new HidEncoderManager;
    const auto hidController = TxController::forNativeDevice(&m_radioModel, m_hidEncoder);
    m_hidEncoder->moveToThread(m_extCtrlThread);
    fenceDeviceDisconnect(m_hidEncoder, &HidEncoderManager::connectionChanged, this, hidController);
    m_tmate2OverlayTimer.setSingleShot(true);
    connect(&m_tmate2OverlayTimer, &QTimer::timeout, this, [this] {
        m_tmate2Overlay = TMate2Overlay::None;
        m_tmate2OverlayUntilMs = 0;
        updateTMate2Display();
        updateTMate2Indicators();
        restartTMate2IdleTimer();
    });
    m_tmate2IdleTimer.setSingleShot(true);
    connect(&m_tmate2IdleTimer, &QTimer::timeout, this, [this] {
        blankTMate2Display();
    });

    // Hold-detection timers for RC-28 F1/F2 — single-shot 600 ms, one per key so
    // both can be held at once without clobbering each other's state. (#3323)
    for (int i = 0; i < 2; ++i) {
        const int btn = i + 1;
        m_rc28HoldTimer[i] = new QTimer(this);
        m_rc28HoldTimer[i]->setSingleShot(true);
        m_rc28HoldTimer[i]->setInterval(600);
        connect(m_rc28HoldTimer[i], &QTimer::timeout, this, [this, btn] {
            m_rc28HoldConsumed[btn - 1] = true;
            const QString holdField = (btn == 1) ? QStringLiteral("f1Hold")
                                                 : QStringLiteral("f2Hold");
            const QString dflt = (btn == 1) ? QStringLiteral("TuneFast")
                                            : QStringLiteral("ModeCycle");
            const QString actionName = HidEncoderManager::rc28MappingField(holdField, dflt);
            if (actionName.isEmpty() || actionName == "None") return;
            // Hold actions are latched toggles: each hold press flips the state and
            // it stays that way until the next hold press.
            dispatchHidAction(actionName, QString("F%1 hold").arg(btn), m_rc28Inputs[btn - 1]);
        });
    }

    // Auto-snap timer: fires 600 ms after the last RC-28 encoder step and snaps
    // to the nearest 1 kHz using IncrementalTune (no spectrum recenter). (#3841)
    m_hidSnapTimer = new QTimer(this);
    m_hidSnapTimer->setSingleShot(true);
    m_hidSnapTimer->setInterval(600);
    connect(m_hidSnapTimer, &QTimer::timeout, this, [this] {
        if (auto* s = activeSlice()) {
            if (s->isLocked()) return;
            const double snapped = std::round(s->frequency() * 1000.0) / 1000.0;
            if (std::abs(snapped - s->frequency()) > 1e-9)
                applyTuneRequest(s, snapped, TuneIntent::IncrementalTune, "rc28-autosnap");
            m_flexTargetMhz = snapped;
        }
    });

    // Load RC-28 sensitivity and auto-snap from persisted settings.
    m_hidSensitivity = HidEncoderManager::rc28MappingField("sensitivity", "1").toInt();
    if (m_hidSensitivity < 1) m_hidSensitivity = 1;
    m_hidAutoSnap = HidEncoderManager::rc28MappingField("autoSnap", "False") == "True";

    // Per-encoder action dispatch — routes each dial to its configured action.
    // applyFlexControlWheelAction handles coalescing internally for frequency.
    connect(m_hidEncoder, &HidEncoderManager::tuneSteps,
            this, [this](int encoderIndex, int steps) {
        if (m_hidEncoder->isTMate2())
            noteTMate2Interaction();
        // Fast/Fine direct-tune mode (frequency only) — respect the slice lock
        // here since this path bypasses applyFlexControlWheelAction's own guard.
        // Fast mode: 100 Hz per tick. Fine mode: 1 Hz per tick.
        if (encoderIndex == 0 && (m_hidFastTune || m_hidFineTune)) {
            if (auto* s = activeSlice()) {
                if (s->isLocked()) { s->notifyTuneBlockedByLock(); return; }
                const double stepMhz = m_hidFastTune ? 0.0001 : 0.000001;
                applyTuneRequest(s, s->frequency() + steps * stepMhz,
                                 TuneIntent::IncrementalTune,
                                 m_hidFastTune ? "rc28-fast" : "rc28-fine");
            }
            return;
        }
        const bool isTMate2 = m_hidEncoder->isTMate2();
        const QString actionId = AppSettings::instance()
            .value(QString(isTMate2 ? "TMate2EncoderAction%1" : "HidEncoderAction%1")
                       .arg(encoderIndex),
                   isTMate2 ? tmate2EncoderDefaultAction(encoderIndex)
                             : MainWindow::hidEncoderDefaultAction(encoderIndex))
            .toString();
        // RC-28 sensitivity divider and auto-snap (#3841).
        // Only applies to encoder 0 on the RC-28 (the single tuning knob),
        // and only when that encoder is mapped to frequency tuning.
        if (m_hidEncoder->isRC28Compatible() && encoderIndex == 0
                && actionId == QLatin1String("WheelFrequency")) {
            if (m_hidSensitivity > 1) {
                // Direction reversal clears the accumulator so pulses from the
                // previous direction don't bleed into the new one.
                if (m_hidPulseAccum != 0 && ((steps > 0) != (m_hidPulseAccum > 0)))
                    m_hidPulseAccum = 0;
                m_hidPulseAccum += steps;
                const int fired = m_hidPulseAccum / m_hidSensitivity;
                m_hidPulseAccum -= fired * m_hidSensitivity;
                if (fired == 0) {
                    if (m_hidAutoSnap) m_hidSnapTimer->start();
                    return;
                }
                steps = fired;
            }
            if (m_hidAutoSnap) m_hidSnapTimer->start();
        }
        applyFlexControlWheelAction(actionId, steps);
    });

    // Contour shuttle ring (#5928). The ring reports its position only when
    // it moves, so a timer integrates the held position into steps.
    m_shuttleTimer = new QTimer(this);
    m_shuttleTimer->setInterval(40);
    connect(m_shuttleTimer, &QTimer::timeout, this, &MainWindow::onShuttleTick);
    connect(m_hidEncoder, &HidEncoderManager::shuttleChanged,
            this, &MainWindow::onShuttleChanged);
    // Second line of defence: the manager returns the ring to 0 in close(),
    // but a teardown of the controller thread that bypasses close() must not
    // leave the radio tuning either.
    connect(m_hidEncoder, &HidEncoderManager::connectionChanged,
            this, [this](bool connected, const QString&) {
        if (!connected)
            stopShuttle();
    });

    connectDeviceInput(m_hidEncoder, &HidEncoderManager::buttonPressed, this, hidController,
            [this](int button, int action, const std::shared_ptr<TxController>& controller) {

        // ── RC-28 F1 / F2: deferred press + hold detection (#3323) ──────────
        // Per-key state (index 0=F1, 1=F2) so the two keys are independent.
        // On press (action==0): start that key's 600 ms hold timer; do NOT fire
        // the short-press action yet.  On the timer firing: run the hold action
        // and set the key's consumed flag.  On release (action==1): if the timer
        // didn't fire, run the short-press action; otherwise clear the flag.
        if (m_hidEncoder->isRC28Compatible() && (button == 1 || button == 2)) {
            const int i = button - 1;
            if (action == 0) {
                m_rc28Inputs[i] = controller;
                m_rc28HoldConsumed[i] = false;
                m_rc28HoldTimer[i]->start();
            } else {  // action == 1 (release)
                if (!m_rc28Inputs[i] || !controller
                    || !m_rc28Inputs[i]->captureProgram(TxController::Activity::Mox).request()
                            .sameInputEpoch(controller->captureProgram(TxController::Activity::Mox).request())) {
                    return;
                }
                m_rc28HoldTimer[i]->stop();
                if (!m_rc28HoldConsumed[i]) {
                    // Short press — fire on release
                    const QString dflt = (button == 1) ? QStringLiteral("StepUp")
                                                       : QStringLiteral("StepDown");
                    const QString pressField = (button == 1) ? QStringLiteral("f1Press")
                                                             : QStringLiteral("f2Press");
                    const QString actionName =
                        HidEncoderManager::rc28MappingField(pressField, dflt);
                    if (!actionName.isEmpty() && actionName != "None")
                        dispatchHidAction(actionName,
                                          QString("F%1 press").arg(button), m_rc28Inputs[i]);
                }
                m_rc28HoldConsumed[i] = false;
                // Update the LEDs once the button is up. We never write LEDs
                // while a button is held (that broke the F1 LED); this is the
                // single post-release write, matching FlexRC-28's model. The
                // small delay lets the release report settle first.
                QTimer::singleShot(80, this, [this]{ updateRC28Leds(); });
            }
            return;
        }

        QString actionName;
        if (m_hidEncoder->isRC28Compatible() && button == 3) {
            // RC-28 TX bar is hardwired to PTT (mode configured in the RC-28
            // dialog); it is not remappable via the generic HID-key settings.
            actionName = QStringLiteral("PTT");
        } else if (m_hidEncoder->isTMate2() && button >= 1 && button <= 6) {
            actionName = AppSettings::instance()
                .value(QString("TMate2KeyAction%1").arg(button - 1),
                       tmate2KeyDefaultAction(button - 1))
                .toString();
        } else if (m_hidEncoder->isTMate2() && button >= 9 && button <= 11) {
            const int enc = button - 9;
            actionName = AppSettings::instance()
                .value(QString("TMate2PushAction%1").arg(enc),
                       tmate2PushDefaultAction(enc))
                .toString();
        } else if (button >= 1 && button <= 8) {
            // Generic HID keys (StreamDeck+ LCD buttons 1–8).
            actionName = AppSettings::instance()
                .value(QString("HidKeyAction%1").arg(button - 1), QStringLiteral("None"))
                .toString();
        } else if (button >= 9 && button <= 12) {
            // Encoder press buttons — settings key HidEncoderPushAction{0-3}
            const int enc = button - 9;
            actionName = AppSettings::instance()
                .value(QString("HidEncoderPushAction%1").arg(enc),
                       MainWindow::hidEncoderDefaultPushAction(enc))
                .toString();
        } else {
            return;
        }

        if (actionName == "None" || actionName.isEmpty()) return;

        // PTT: behaviour depends on the RC28Mapping pttMode field, but only
        // when the source is the RC-28 TX bar.  Generic HID keys bound to
        // "PTT" (e.g. StreamDeck+) always use momentary so they are not
        // affected by the RC-28 latched-PTT setting.
        if (actionName == QStringLiteral("PTT")) {
            if (!m_radioModel.isConnected() || !controller) return;
            const bool latched = m_hidEncoder->isRC28Compatible()
                && HidEncoderManager::rc28MappingField("pttMode", "Momentary") == "Latched";
            if (latched) {
                // Toggle on press only; ignore release.
                if (action == 0) {
                    if (!controller->valid()) { return; }
                    m_rc28PttLatched = !m_rc28PttLatched;
                    const auto input = controller->capture(TxController::Activity::Mox);
                    if (m_rc28PttLatched) { (void)input.start(); } else { input.stop(); }
                    if (m_rc28MappingDialog && m_hidEncoder->isRC28Compatible())
                        m_rc28MappingDialog->appendButtonEvent(
                            "TX bar press",
                            m_rc28PttLatched ? "TX ON (Latched)" : "TX OFF (Unlatched)");
                }
            } else {
                // Momentary: hold = TX on, release = TX off.
                const auto input = action == 0 ? controller->capture(TxController::Activity::Mox)
                                               : controller->current(TxController::Activity::Mox);
                if (action == 0) { (void)input.start(); } else { input.stop(); }
                if (m_rc28MappingDialog && m_hidEncoder->isRC28Compatible())
                    m_rc28MappingDialog->appendButtonEvent(
                        "TX bar",
                        action == 0 ? "TX ON (Momentary)" : "TX OFF (Momentary)");
            }
            return;
        }

        // All other actions fire only on press.
        if (action != 0) return;

        // All remaining actions share the same dispatch path used by
        // hold-detection and short-press-on-release.  (#3323)
        dispatchHidAction(actionName, QString("key %1 press").arg(button), controller);
    });

    connect(m_hidEncoder, &HidEncoderManager::connectionChanged,
            this, [this](bool connected, const QString& name) {
        qCDebug(lcDevices) << "HID encoder:" << (connected ? "connected" : "disconnected") << name;
        if (connected) {
            if (m_hidEncoder->isTMate2())
                noteTMate2Interaction();
            refreshStreamDeckLabels();
            m_lastRC28LedByte = 0xFF;  // force write to re-init LEDs on (re)connect
            updateRC28Leds();
            updateTMate2Display();
            updateTMate2Indicators();
        } else if (m_hidEncoder->isRC28Compatible()) {
            // RC-28 gone: stop any in-flight hold timers so they can't fire an
            // action for an absent encoder, and clear RC-28 stateful flags so a
            // reconnect starts from a clean state. (m_openVid/Pid survive close(),
            // so isRC28Compatible() still identifies the departed device here.)
            for (int i = 0; i < 2; ++i) {
                m_rc28HoldTimer[i]->stop();
                m_rc28HoldConsumed[i] = false;
            }
            m_hidFastTune = false;
            m_hidFineTune = false;
            if (m_rc28PttLatched) {
                // Safety: never leave the radio keyed if a latched-TX RC-28 is
                // unplugged. Drop TX and clear the latch.
                m_rc28PttLatched = false;
                // The device's fenced cleanup owns its release; do not stop
                // a keyboard/bridge transmission while clearing this UI latch.
            }
        } else {
            m_tmate2IdleTimer.stop();
            m_tmate2DisplayBlanked = false;
        }
    });

    // RC-28 TX LED: mirror actual transmit state (interlock) to the device's
    // red TRANSMIT LED.  transmittingChanged fires from both setMox()
    // (optimistic user edge) and setTransmitting() (CW break-in / VOX /
    // footswitch), so the LED tracks all TX sources correctly. (#3313)
    connect(&m_radioModel.transmitModel(), &TransmitModel::transmittingChanged,
            this, [this](bool tx) {
        updateRC28Leds();
        updateTMate2Display();
        updateTMate2Indicators();
        if (!tx) m_tmate2TxWatts = 0.0f;  // reset cached watts when leaving TX
    });

    // RC-28 F-key LED for a Mute hold action — mute is global (not slice-scoped),
    // so refresh whenever it changes from any source (RC-28, GUI, MIDI…).
    connect(m_audio, &AudioEngine::mutedChanged,
            this, [this](bool) { updateRC28Leds(); });

    // StreamDeck native integration removed — drive it over TCI instead.
#endif

    // Ulanzi Dial backend.  One concrete implementation per platform —
    // EvdevEncoderManager on Linux (EVIOCGRAB-exclusive),
    // UlanziDialWindowsManager on Windows (hidapi polling),
    // UlanziDialMacOSManager on macOS (IOKit with seize-device).
    // All three expose the same Qt signal contract via the
    // UlanziDialBackend alias.  See #3232 for design notes.
    m_dialBackend = new UlanziDialBackend;
    const auto dialController = TxController::forNativeDevice(&m_radioModel, m_dialBackend);
    fenceDeviceDisconnect(m_dialBackend, &UlanziDialBackend::connectionChanged, this, dialController);
#ifndef Q_OS_MACOS
    // macOS keeps the backend on the main thread: IOHIDManager schedules
    // its callbacks on a CFRunLoop, and only the main thread has one
    // integrated with Qt's event loop on macOS.  Linux + Windows
    // backends run cleanly on the dedicated ExtControllers thread.
    m_dialBackend->moveToThread(m_extCtrlThread);
#endif


    connect(m_dialBackend, &UlanziDialBackend::tuneSteps,
            this, [this](int steps) {
        const QString actionId = UlanziDialMappings::rotaryAction();
        applyFlexControlWheelAction(actionId, steps);
    });

    // One-shot claim of the pre-#4611 flat mapping keys, before the first
    // lookup.  AGENTS.md "Settings Migration": run once at feature startup,
    // not on every access.
    UlanziDialMapperDialog::migrateLegacyMappings();

    connectDeviceInput(m_dialBackend, &UlanziDialBackend::buttonEvent, this, dialController,
            [this](const QString& signature, int action, const std::shared_ptr<TxController>& controller) {
        // Look up which pill this hardware signature is bound to (the
        // signature ↔ pill mapping is immutable, in kPillSpecs).  Then
        // look up the user-chosen action for that pill in AppSettings.
        const QString pillId = UlanziDialMapperDialog::pillForSignature(signature);
        if (pillId.isEmpty()) {
            qDebug() << "Ulanzi Dial: unmapped signature" << signature;
            return;
        }
        // Read the user-bound action; fall back to the built-in default
        // for this pill so first-launch bindings work without the user
        // having opened the mapper dialog at all.
        const QString actionId = UlanziDialMapperDialog::actionForPill(pillId);
        // Action IDs are prefix-tagged to disambiguate registries:
        //   "None"         — intentionally unassigned
        //   "shortcut:ID"  — invoke ShortcutManager handler
        //   "midi:ID"      — invoke MidiControlManager setter (Toggle
        //                    flips current value; Trigger sends rangeMax)
        if (actionId == "None") return;
        if (actionId.startsWith(QLatin1String("shortcut:"))) {
            const QString id = actionId.mid(QStringLiteral("shortcut:").size());

            // Momentary/hold actions (PTT hold, CW keying) have null QShortcut
            // handlers; handle press (1) and release (0) here. No
            // textEntryCaptured()/m_keyboardShortcutsEnabled gates: a dedicated
            // dial button is not ambiguous with typing, and hardware PTT must
            // work while a text field has focus.
            if (id == QLatin1String(kPttHoldActionId)) {
                if (!m_radioModel.isConnected() || !controller) return;
                const auto input = action == 1 ? controller->capture(TxController::Activity::Mox)
                                               : controller->current(TxController::Activity::Mox);
                if (action == 1) { (void)input.start(); }
                else if (action == 0) { input.stop(); }
                return;
            }

            if (id == QLatin1String(kCwStraightKeyActionId) ||
                id == QLatin1String(kCwLeftPaddleActionId) ||
                id == QLatin1String(kCwRightPaddleActionId)) {
                if (!m_radioModel.isConnected()) return;
                if (action != 1 && action != 0) return;
                (void)handleScopedCwMomentaryShortcut(id, action == 1, controller, false);
                return;
            }

            // Discrete shortcuts only trigger on press (action == 1)
            if (action != 1) return;

            auto* a = m_shortcutManager.action(id);
            if (a && a->keysTx) { (void)fireShortcutAction(id, true, controller); }
            else if (a && a->handler) { a->handler(); }
            else qDebug() << "Ulanzi Dial: unknown shortcut" << id;
        }
#ifdef HAVE_MIDI
        else if (actionId.startsWith(QLatin1String("midi:"))) {
            const QString id = actionId.mid(QStringLiteral("midi:").size());
            const auto* p = m_midiControl ? m_midiControl->findParam(id) : nullptr;
            if (p && (action == 1 || action == 0)) {
                const float value = p->type == MidiParamType::Toggle ? -1.0f
                    : action == 1 ? p->rangeMax : p->rangeMin;
                if (p->type == MidiParamType::Gate || action == 1) {
                    if (dispatchScopedMidiTx(id, value, controller)) { return; }
                } else if (dispatchScopedMidiTx(id, 0.0f, {})) { return; }
            }
            if (!p || !p->setter) {
                qDebug() << "Ulanzi Dial: unknown MIDI param" << id;
            } else if (p->type == MidiParamType::Toggle) {
                if (action != 1) return;
                const float mid = (p->rangeMin + p->rangeMax) / 2.0f;
                const float cur = p->getter ? p->getter() : p->rangeMin;
                p->setter(cur > mid ? p->rangeMin : p->rangeMax);
            } else if (p->type == MidiParamType::Trigger) {
                if (action != 1) return;
                p->setter(p->rangeMax);
            } else if (p->type == MidiParamType::Gate) {
                if (action != 1 && action != 0) return;
                if (action == 1) {
                    m_dialActiveMidiGates.insert(id);
                    p->setter(p->rangeMax);
                } else if (action == 0) {
                    if (m_dialActiveMidiGates.remove(id)) {
                        p->setter(p->rangeMin);
                    }
                }
            }
        }
#endif
        else {
            qDebug() << "Ulanzi Dial:" << pillId << "→ unknown action" << actionId;
        }
    });

    connect(m_dialBackend, &UlanziDialBackend::connectionChanged,
            this, [this](bool connected, const QString& name) {
        qDebug() << "Ulanzi Dial:" << (connected ? "connected" : "disconnected") << name;
        if (!connected) {
#ifdef HAVE_MIDI
            // Snapshot and clear before driving any setter: the set must not be
            // live while the setters run.
            const QSet<QString> heldGates = m_dialActiveMidiGates;
            m_dialActiveMidiGates.clear();
            for (const QString& id : heldGates) {
                const auto* p = m_midiControl ? m_midiControl->findParam(id) : nullptr;
                if (p && p->setter) {
                    p->setter(p->rangeMin);
                }
            }
#endif
            // The device's captured inputs are fenced at disconnect above.
            // Native keyboard holds are independent and remain untouched.
        }
    });

    // Kick off detection on the external-controller thread. On by default:
    // every backend only claims a dial it has detected, so on macOS the
    // Input Monitoring prompt (#3257) reaches only users who own one.
    applyUlanziDialEnabled();

    // Start the external controller thread — objects are already moved
    m_extCtrlThread->start();

    // Init that must happen on the worker thread (serial port open, etc.)
#ifdef HAVE_SERIALPORT
    QMetaObject::invokeMethod(m_serialPort, [this] {
        m_serialPort->loadSettings();
    });
    m_flexControl->setInvertDirection(
        AppSettings::instance().value("FlexControlInvertDir", "False").toString() == "True");
    if (AppSettings::instance().value("FlexControlAutoDetect", "True").toString() == "True") {
        QString fcPort = FlexControlManager::detectPort();
        if (!fcPort.isEmpty()) {
            QMetaObject::invokeMethod(m_flexControl, [this, fcPort] {
                m_flexControl->open(fcPort);
            });
        }
    }
#endif
#ifdef HAVE_MIDI
    if (MidiSettings::instance().autoConnect()) {
        // ANAN fork build 1223: every controller that was connected.
        const QStringList devs = MidiSettings::instance().lastDevices();
        if (!devs.isEmpty()) {
            QMetaObject::invokeMethod(m_midiControl, [this, devs] {
                for (const QString& dev : devs)
                    m_midiControl->openPortByName(dev);
            });
        }
    }
#endif

#ifdef HAVE_HIDAPI
    // One-time migration: existing users had HidEncoderAutoDetect=True
    // with the old always-on loadSettings() pattern, and a working
    // RC-28 / PowerMate / Shuttle / StreamDeck+.  Honour that prior
    // intent on first launch after this upgrade so their controller
    // doesn't silently stop working until they discover the new
    // checkbox.  Only flips the new key once; subsequent toggles in
    // Radio Setup → Serial own it from then on.
    {
        auto& s = AppSettings::instance();
        if (!s.contains("HidEncoderEnabled")) {
            // Old code treated absence of HidEncoderAutoDetect as True (implicit default).
            // Match that: if the key was never written, the user had HID on.
            const bool hadAutodetect =
                s.value("HidEncoderAutoDetect", "True").toString() == "True";
            s.setValue("HidEncoderEnabled", hadAutodetect ? "True" : "False");
        } else if (!s.contains("HidEncoderEnabledMigrationV2")) {
            // V2 fix: the first migration wrote "False" for users who never set
            // HidEncoderAutoDetect (old implicit default was True, not False).
            // Correct those installs: if AutoDetect is absent they had it on.
            if (s.value("HidEncoderEnabled") == "False" &&
                    !s.contains("HidEncoderAutoDetect")) {
                s.setValue("HidEncoderEnabled", "True");
            }
            s.setValue("HidEncoderEnabledMigrationV2", "True");
        }
    }
    // HID autodetect is off by default (#3257): hid_open() on macOS seizes the
    // device and prompts for Input Monitoring even with no encoder attached.
    // One-shot migration of F1/F2 from HidKeyAction0/1 to RC28Mapping (#3323),
    // run regardless of HID enable so a later enable finds them.
    {
        auto& s = AppSettings::instance();
        if (!s.contains("RC28Mapping")) {
            const QString k0 = s.value("HidKeyAction0", "StepUp").toString();
            const QString k1 = s.value("HidKeyAction1", "StepDown").toString();
            if (k0 != "StepUp" && !k0.isEmpty() && k0 != "None")
                HidEncoderManager::setRc28MappingField("f1Press", k0);
            if (k1 != "StepDown" && !k1.isEmpty() && k1 != "None")
                HidEncoderManager::setRc28MappingField("f2Press", k1);
        }
    }
    if (AppSettings::instance().value("HidEncoderEnabled", "False").toString() == "True") {
        QMetaObject::invokeMethod(m_hidEncoder, [this] {
            m_hidEncoder->loadSettings();
        });
    }
#endif
}

#ifdef HAVE_MIDI
// ANAN fork build 316: the slice a MIDI VFO knob tunes. One knob bound (A or
// B, either): the active slice, as the single knob always did. Both bound:
// knob A tunes slice A, knob B slice B (letters from the slice id, 0 = A),
// whichever is active; a VFO that does not exist is not tuned.
SliceModel* MainWindow::midiTuneKnobSlice(bool knobB) const
{
    bool boundA = false;
    bool boundB = false;
    if (m_midiControl) {
        for (const MidiBinding& b : m_midiControl->bindings()) {
            boundA = boundA || b.paramId == QLatin1String("rx.tuneKnob");
            boundB = boundB || b.paramId == QLatin1String("rx.tuneKnobB");
        }
    }
    if (!(boundA && boundB))
        return activeSlice();
    return m_radioModel.slice(knobB ? 1 : 0);
}
#endif

// ANAN fork build 852: the serial lines on the radio keyer's Dot / Dash --
// Dot = dot paddle or the PTT line, Dash = dash paddle or the key line.
void MainWindow::pushSerialRadioCwLines()
{
    m_radioModel.ananCwPaddleBits(m_serialRadioDit || m_serialRadioPtt,
                                  m_serialRadioDah || m_serialRadioKey);
}

} // namespace AetherSDR
