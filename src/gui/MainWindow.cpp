// ─────────────────────────────────────────────────────────────────────────────
// ⚠️  MainWindow is DECOMPOSED (#3351). This file is NOT the default home for new
//     feature code. Feature lifecycle/handlers belong in the matching
//     MainWindow_*.cpp sibling TU; per-object signal wiring belongs in
//     MainWindow_Wiring.cpp. Add here only for genuinely cross-cutting state
//     (central members, the constructor's wireXxx() calls, a guard inside a
//     function that itself can't move). When in doubt, see the map + decision
//     guide: docs/architecture/mainwindow-decomposition.md
// ─────────────────────────────────────────────────────────────────────────────

#include "MainWindow.h"
#include "gui/RecallSnapshot.h"
#include "gui/SliceLabel.h"
#include "core/ForkDataDir.h"
#include <utility>
#include "core/AppActivity.h"
#include "core/backends/AutoRfGainControl.h"

#include "MainWindowHelpers.h"
#include "MixerControlAvailability.h"
#include "WindowGeometryRestore.h"

#include "models/Ctr2ProxyModel.h"
#include "models/CwDecodeSettings.h"
#include "DisplaySettings.h"
#ifdef HAVE_MQTT
#include "MqttApplet.h"
#include "MqttSettingsDialog.h"
#include "core/MqttAntennaAlias.h"
#include "core/MqttRadioState.h"
#include "core/MqttSettings.h"
#endif
#include "ConnectionPanel.h"
#include "Theme.h"
#include "ClientDisconnectDialog.h"
#include "ConnectedStationsDialog.h"
#include "TitleBar.h"
#include "RadioTabBar.h"
#include "WindowCaptionButtons.h"
#include "WindowChrome.h"
#ifdef Q_OS_MACOS
#include "mac/NativeWindowTitle.h"
#endif
#include "PanRecenterPolicy.h"
#include "PanadapterApplet.h"
#ifdef AETHER_ASR_ENABLED
#include "CopyAssistController.h"
#endif
#include "PanadapterStack.h"
#include "PanSliceTitle.h"
#include "gui/MiniPanApplet.h"
#include "gui/MiniPanScope.h"
#include "gui/MiniPanReslice.h"
#include "PanLayoutDialog.h"
#include "core/CwRecordGate.h"        // micTapOwnsRecorder — carried explicitly (AGENTS.md, #3532)
#include "core/RadioMessageTypes.h"   // MessageSeverity for onRadioMessage
#include "core/LogManager.h"
#include "core/ShutdownTrace.h"
#include "core/PerfTelemetry.h"
#include "core/PeripheralSettings.h"
#include "core/VoiceSignalDetector.h"
#include "core/StreamStatus.h"
#include "models/PanadapterModel.h"
#include "models/RadioStatusOwnership.h"
#include "models/ReceiverSlotCount.h"
#include "models/Nr2SettingsModel.h"
#include "PanZoomModeGate.h"
#include "ClientFftSmoothingGate.h"
#include "SpectrumWidget.h"
#ifdef AETHER_GPU_SPECTRUM
#include <QRhiWidget>
#endif
#include "SpectrumOverlayMenu.h"
#include "VfoWidget.h"
#include "AppletPanel.h"
#include "CwApplet.h"
#include "BandApplet.h"   // build 858
#include "ExtraButtonsApplet.h"   // build 868
#include "PsApplet.h"
#include "FmApplet.h"   // build 1230
#include "RecApplet.h"  // build 1240
#include "containers/ContainerManager.h"
#include "RxApplet.h"
#include "AnanRxDspStore.h"
#include "SMeterWidget.h"
#include "TunerApplet.h"
#include "TxApplet.h"
#include "VkampApplet.h"
#include "Kpa1500Applet.h"
#include "PhoneCwApplet.h"
#include "EqApplet.h"
#include "WaveApplet.h"
#include "ClientEqApplet.h"
#include "ClientEqEditor.h"
#include "ClientCompApplet.h"
#include "ClientCompEditor.h"
#include "ClientGateApplet.h"
#include "ClientGateEditor.h"
#include "ClientDeEssApplet.h"
#include "ClientTubeApplet.h"
#include "ClientTubeEditor.h"
#include "ClientPuduApplet.h"
#include "ClientPuduEditor.h"
#include "ClientReverbApplet.h"
#include "AetherialAudioStrip.h"
#include "core/ChannelStripPresets.h"
#include "core/AetherRxProfiles.h"   // build 978
#include "StripFinalOutputPanel.h"
#include "ClientChainApplet.h"
#include "core/ClientComp.h"
#include "core/ClientEq.h"
#include "core/ClientGate.h"
#include "core/ClientDeEss.h"
#include "core/ClientTube.h"
#include "core/ClientPudu.h"
#include "core/ClientReverb.h"
#include "core/CwTrace.h"
#include "core/CwSidetoneGenerator.h"
#include "core/CwxLocalKeyer.h"
#include "core/IambicKeyer.h"
#include "CatControlApplet.h"
#include "DaxApplet.h"
#include "TciApplet.h"
#include "DaxIqApplet.h"
#include "AntennaGeniusApplet.h"
#include "ShackSwitchApplet.h"
#include "RadioSetupDialog.h"
#include "AgcCalibrationDialog.h"
#include "AudioDeviceChangeDialog.h"
#include "NetworkDiagnosticsDialog.h"
#include "SystemInfoDialog.h"
#include "MemoryHistoryRing.h"
#include "CpuHistoryRing.h"
#include "UiTickLagMeter.h"
#include "PropDashboardDialog.h"
#include "MemoryCommands.h"
#include "MemoryDialog.h"
#include "DxClusterDialog.h"
#ifdef HAVE_WEBSOCKETS
#include "FreeDvReporterDialog.h"
#endif
#include "Ax25HfPacketDecodeDialog.h"
#include "PskReporterMapDialog.h"
#include "FlexControlDialog.h"
#include "RttyKeyerPanel.h"   // build 1109
#include "CwxPanel.h"
#include "DvkAvailabilityGate.h"
#include "models/VoiceKeyerController.h"
#include "VoiceModeGate.h"
#include "DvkPanel.h"
#include "StatusIndicator.h"
#include "core/DvkWavTransfer.h"
#include "AmpApplet.h"
#include "GpsLocationDialog.h"   // applyCapabilitiesToUi() closes it when hasGpsLocation goes false
#include "PersistentDialog.h"
#include "ProfileManagerDialog.h"
#include "ProfileImportExportDialog.h"
#include "TxBandDialog.h"
#include "SupportDialog.h"
#include "SliceTroubleshootingDialog.h"
#include "ShortcutDialog.h"
#include "MultiFlexDialog.h"
#include "Nr2WisdomDialog.h"
#include "HelpDialog.h"
#include "ThemeEditorDialog.h"
#include "WhatsNewDialog.h"
#include "models/SliceModel.h"
#include "models/MeterModel.h"
#include "models/BandDefs.h"
#include "models/BandPlanManager.h"
#include "models/XvtrPolicy.h"
#include "core/BandStackSettings.h"
#include "gui/BandStackPanel.h"
#include "gui/WindowShowState.h"
#include "models/TunerModel.h"
#include "models/TransmitModel.h"
#include "models/EqualizerModel.h"
#ifdef HAVE_MIDI
#include "core/MidiSettings.h"
#include "MidiMappingDialog.h"
#endif
#ifdef HAVE_HIDAPI
#include "RC28MappingDialog.h"
#endif
#include "core/UlanziDialBackend.h"
#include "UlanziDialMapperDialog.h"
#include "AetherRxDialog.h"
#include "core/TxKeyingMarker.h"
#include "ModeFilterPresets.h"
#include "StripEqPanel.h"
#include "AetherDspWidget.h"
#include "WaveformsDialog.h"
#include "ClientRxDspApplet.h"
#include "DspParamPopup.h"
#include "GuardedSlider.h"
#include "MeterSlider.h"
#include "FramelessResizer.h"
#include "FramelessWindowTitleBar.h"
#include "FramelessMessageBox.h"
#include "ForkDisplayDefaults.h"
#include "core/backends/anan/AnanUiState.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <functional>
#include <QApplication>
#include <QAudioDevice>
#include <QGuiApplication>
#include <QProcess>
#include <QScreen>
#include <QTimer>
#include <thread>
#include <QLibrary>
#include <QDateTime>
#include <QIcon>
#include <QCursor>
#include <QKeyEvent>
#include <QWindowStateChangeEvent>
#include <QMouseEvent>
#include <QHelpEvent>
#include <QWindow>
#include <QPixmap>
#include <QImage>
#include <QBuffer>
#include <QFont>
#include <QFontMetrics>
#include <QFontMetricsF>   // build 1022
#include <QWidgetAction>
#include <QPainter>
#include <QPainterPath>
#include <QtMath>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>   // build 829
#include <cstring>       // build 829
#include <QSplitter>
#include <QMenuBar>
#include <QDialog>
#include <QLineEdit>
#include <QCheckBox>
#include <QMenu>
#include <QStyle>   // build 978
#include <QAction>
#include <QActionGroup>
#include <QAbstractSlider>
#include <QLabel>
#include <QCloseEvent>
#include <QMessageBox>
#include <QPushButton>
#include <QShortcut>
#include <QScrollArea>
#include <QSizeGrip>
#include <QStatusBar>
#include <QFrame>
#include <QFileDialog>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include "core/VersionNumber.h"
#include <QPointer>
#include <QTextEdit>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QComboBox>
#include <QProgressBar>
#include <QThread>
#include <QToolTip>
#include <QMediaDevices>
#include "core/AppSettings.h"
#include "core/ModuleFiles.h"
#include "core/AudioDevicePreferencePolicy.h"
#include "core/NnrSettings.h"
#include "core/AutomationServer.h"
#include "core/SpotCommandPolicy.h"
#include "core/SpotModeResolver.h"
#ifdef HAVE_RADE
#include "core/RADEEngine.h"
#include "RadeApplet.h"
#endif
#include "core/backends/flex/PanadapterStream.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/hl2/Hl2Backend.h"  // dynamic_cast for WDSP setup progress
#include "core/backends/hl2/Hl2AudioMixer.h"   // build 373: the direct loudspeaker feed
#include "workspace/WorkspaceController.h"  // prepareShutdown (phase 7 canvas windows)
#include "workspace/WorkspaceWindow.h"      // shutdown sweep of hidden windows (M1)
#if defined(Q_OS_MACOS)
#include "core/VirtualAudioBridge.h"
#include <QFileInfo>
#elif defined(HAVE_PIPEWIRE)
#include "core/PipeWireAudioBridge.h"
#endif
#include <QDebug>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX  // guard against redefinition when an earlier include/toolchain predefines it (#4031)
#endif
#include <windows.h>
#include <windowsx.h>
#include <psapi.h>
#include <dwmapi.h>
#include <QOperatingSystemVersion>
#else
#include <sys/resource.h>
#ifdef Q_OS_MACOS
#include <mach/mach.h>
#include <mach/task.h>
#include <mach/task_info.h>
#endif
#endif
#include <QLocale>
#include <QFile>
#include <QStandardPaths>
#include "core/ThemeManager.h"
#include "core/fdv/FdvState.h"   // build 572

namespace AetherSDR {

namespace {

// ANAN fork build 828 (operator, 27.11): two red lines crossing the TX
// indicator while transmitting is not possible for any reason. Drawn over the
// label, transparent for the mouse (a click still works as MOX).
class TxBlockedCross : public QWidget
{
public:
    explicit TxBlockedCross(QWidget* parent) : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        QColor red = ThemeManager::instance().color(QStringLiteral("color.accent.danger"));
        if (!red.isValid())
            red = QColor(0xe0, 0x30, 0x30);
        p.setPen(QPen(red, 2.5, Qt::SolidLine, Qt::RoundCap));
        const QRectF r = QRectF(rect()).adjusted(5, 5, -5, -5);
        p.drawLine(r.topLeft(), r.bottomRight());
        p.drawLine(r.topRight(), r.bottomLeft());
    }
};

// ANAN fork build 832: runs a function after each resize of the watched
// widget (once its layout has placed the children).
class BarResizeWatcher : public QObject
{
public:
    BarResizeWatcher(QObject* parent, std::function<void()> fn)
        : QObject(parent), m_fn(std::move(fn)) {}

protected:
    bool eventFilter(QObject* obj, QEvent* event) override
    {
        if (event->type() == QEvent::Resize)
            QTimer::singleShot(0, this, [this] { if (m_fn) m_fn(); });
        return QObject::eventFilter(obj, event);
    }

private:
    std::function<void()> m_fn;
};

// Pan-follow edge-margin constants moved to MainWindow_Wiring.cpp (#3351 Phase 1d).
// kPanFollowAnimationDurationMs moved to MainWindow_Wiring.cpp (#3351 Phase 1d).
// kSliderShortcutLeaseMs moved to MainWindow_Shortcuts.cpp (#3351 Phase 1c).
constexpr int kPanadapterSliceCapacityStatusMs = 4000;
// Pan pixel-dimension constants + helpers moved to MainWindowHelpers
// (#3351 Phase 1d) — shared with MainWindow_Wiring.cpp.
// kPanLayoutRestore* constants moved to MainWindowHelpers.h (#3351 Phase 2c).
constexpr const char* kSuppressAudioDeviceNotificationsKey =
    "SuppressAudioDeviceNotifications";
// statusBarCompactLabelStyle()/applyStatusBarCompactLabelStyle() live in
// MainWindowHelpers, shared with MainWindow_Session.cpp's firmware verdict.

int statusBarCompactTextWidth(const QStringList& samples, int horizontalPadding)
{
    QFont font = QApplication::font();
    font.setPixelSize(12);
    const QFontMetrics metrics(font);

    int width = 0;
    for (const QString& sample : samples) {
        width = qMax(width, metrics.horizontalAdvance(sample));
    }
    return width + horizontalPadding;
}

void reserveStatusBarStackWidth(QWidget* stack, const QStringList& samples, int minimumWidth)
{
    if (!stack) {
        return;
    }

    stack->setMinimumWidth(qMax(minimumWidth, statusBarCompactTextWidth(samples, 16)));
}

// The station label's resting type size. Single-token values keep it.
// Build 468 (operator, 16.11): the station box 20 % lower and its type with
// it -- 19 -> 15 px, the box 35 -> 28 px.
constexpr int kStationFontPx = 15;   // build 253: the box 10 % smaller (21 px)

// Property carrying the size the label is currently styled at, so the
// stylesheet is only re-applied when it actually changes.
constexpr char kStationFontPxProperty[] = "aetherStationFontPx";

QString statusBarStationLabelStyle(int fontPx)
{
    return QStringLiteral(
        "QLabel { color: {{color.text.primary}}; font-size: %1px; "
        "background: {{color.background.0}}; "
        "border: 1px solid rgba(255,255,255,128); border-radius: 4px; padding: 2px 11px; }")
        .arg(fontPx);
}

// Floor for the shrink below. Smaller than this stops reading as the station
// identity and starts reading as one more compact telemetry label (those are
// 12px), so a name that will not fit even here is elided instead.
constexpr int kStationMinFontPx = 15;

// Text width a multi-word nickname may occupy before it is shrunk. This is a
// layout budget, not a measurement of any particular string: the station box
// is centred between the radio-info stack and the GPS/reference stack, and at
// full size a two-word nickname pushes into the latter. Against our HL2 this
// resolves to kStationMinFontPx for "Hermes-Lite 2".
constexpr int kStationWideTextBudgetPx = 105;
// Build 256: the box grows with the text up to this, then elides.
constexpr int kStationMaxTextPx = 420;
// Build 256 (operator, 10.11): the box's height, 17 % below the status bar's
// full height it used to stretch to; centred in the bar.
constexpr int kStationBoxHeightPx = 28;   // build 468 (was 35)

// The largest size in [kStationMinFontPx, kStationFontPx] at which the text
// still fits the budget on ONE line. Returns the floor when nothing fits;
// stationFittedText() then elides at that size.
[[maybe_unused]] int stationFittedFontPx(const QString& text)
{
    for (int px = kStationFontPx; px >= kStationMinFontPx; --px) {
        QFont candidate = QApplication::font();
        candidate.setPixelSize(px);
        if (QFontMetrics(candidate).horizontalAdvance(text)
                <= kStationWideTextBudgetPx) {
            return px;
        }
    }
    return kStationMinFontPx;
}

// One line, elided only if it still overruns the budget at the floor size.
[[maybe_unused]] QString stationFittedText(const QString& text, int fontPx)
{
    QFont font = QApplication::font();
    font.setPixelSize(fontPx);
    const QFontMetrics metrics(font);
    if (metrics.horizontalAdvance(text) <= kStationWideTextBudgetPx) {
        return text;
    }
    return metrics.elidedText(text, Qt::ElideRight, kStationWideTextBudgetPx);
}

// Callsign or radio nickname. Single-token values render at kStationFontPx; a
// value with whitespace shrinks to fit one line, down to kStationMinFontPx,
// then elides. Whitespace, not width, is the trigger: HL2 substitutes its
// two-word model string, and widths are too close to separate ("ANT1-AV640"
// 157px vs "Hermes-Lite 2" 170px).
bool setStatusBarStationText(QLabel* label, const QString& text)
{
    if (!label) {
        return false;
    }

    const QString trimmed = text.trimmed();
    // std::any_of over QChar::isSpace rather than a QRegularExpression: this is
    // reached from the MeterModel::hwTelemetryChanged handler, so a per-call
    // pattern compile would land on every PA-temperature delta.
    // Build 256 (operator, 10.11): the box grows with its text -- one size,
    // no shrinking of multi-word names; only an absurdly long one is elided.
    const int fontPx = kStationFontPx;
    QString rendered = trimmed;
    {
        // Build 518: measured in the font the label really draws with (its
        // family and weight come from where it sits in the window).
        label->ensurePolished();
        QFont font = label->font();
        font.setPixelSize(fontPx);
        rendered = QFontMetrics(font).elidedText(trimmed, Qt::ElideRight, kStationMaxTextPx);
    }

    bool changed = false;
    if (label->property(kStationFontPxProperty).toInt() != fontPx) {
        label->setProperty(kStationFontPxProperty, fontPx);
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            label, statusBarStationLabelStyle(fontPx));
        changed = true;
    }
    if (label->text() != rendered) {
        label->setText(rendered);
        changed = true;
    }
    label->ensurePolished();
    // Exactly as wide as its text (build 256): fixed to the size hint.
    // Build 518: and never lower than the text needs.
    const QSize hint = label->sizeHint();
    const int width = hint.width() + 2;
    if (label->minimumWidth() != width || label->maximumWidth() != width) {
        label->setFixedWidth(width);
        changed = true;
    }
    const int height = std::max(kStationBoxHeightPx, hint.height());
    if (label->minimumHeight() != height || label->maximumHeight() != height) {
        label->setFixedHeight(height);
        changed = true;
    }
    return changed;
}

} // namespace

void MainWindow::refitStationLabel()
{
    if (!m_stationNickLabel)
        return;
    if (setStatusBarStationText(m_stationNickLabel, m_stationNickLabel->text()))
        updateStatusBarMinimumWidth();
    layoutBottomCenter();   // build 832: the name stays centred at its new width
}

namespace {

// ANAN fork build 823: the Bottom Panel elements -- id, show key, default.
struct BottomPanelElement {
    const char* id;
    const char* key;
    bool defaultOn;
};
constexpr BottomPanelElement kBottomLeftElements[] = {
    {"ant", "BottomPanelShowAntenna", true},
    {"tx", "BottomPanelShowTx", true},
    {"att", "BottomPanelShowAttenuators", false},
    {"ae", "BottomPanelFastAeDsp", false},
    {"dr", "BottomPanelShowDithRand", false},   // build 824
    {"bands", "BottomPanelShowHamBands", false},   // build 829
    {"swl", "BottomPanelShowSwlBands", false},     // build 951
    {"modes", "BottomPanelShowModes", false},      // build 843
    {"aedsp", "BottomPanelShowAeDspPresets", false},   // build 978
};
constexpr BottomPanelElement kBottomRightElements[] = {
    {"cpu", "BottomPanelShowCpu", true},
    {"utc", "BottomPanelShowUtc", true},
};

bool bottomPanelOn(const BottomPanelElement& e)
{
    return AppSettings::instance()
               .value(QString::fromLatin1(e.key),
                      e.defaultOn ? QStringLiteral("True") : QStringLiteral("False"))
               .toString() == QLatin1String("True");
}

// The saved order of a group: its known ids in the saved order, then any
// missing ones in the default order.
template <size_t N>
QStringList bottomPanelOrder(const char* orderKey, const BottomPanelElement (&elems)[N])
{
    QStringList known;
    for (const auto& e : elems)
        known << QString::fromLatin1(e.id);
    QStringList order;
    const QStringList saved = AppSettings::instance()
                                  .value(QString::fromLatin1(orderKey), QString())
                                  .toString().split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString& id : saved)
        if (known.contains(id) && !order.contains(id))
            order << id;
    for (const QString& id : known)
        if (!order.contains(id))
            order << id;
    return order;
}

// Order, visibility and separators of one group. leadingSep: whether the
// first visible unit needs its separator (something visible stands before
// the group and does not end with a separator of its own).
template <size_t N>
bool layoutBottomGroup(QWidget* group, const char* orderKey,
                       const BottomPanelElement (&elems)[N], bool leadingSep)
{
    auto* lay = group ? qobject_cast<QBoxLayout*>(group->layout()) : nullptr;
    if (!lay)
        return false;
    bool changed = false;
    const QStringList order = bottomPanelOrder(orderKey, elems);
    int pos = 0;
    bool anyBefore = leadingSep;
    for (const QString& id : order) {
        auto* unit = group->findChild<QWidget*>(QStringLiteral("bottomUnit_") + id,
                                                Qt::FindDirectChildrenOnly);
        if (!unit)
            continue;
        if (lay->indexOf(unit) != pos) {
            lay->removeWidget(unit);
            lay->insertWidget(pos, unit);
            changed = true;
        }
        ++pos;
        bool on = false;
        for (const auto& e : elems)
            if (id == QLatin1String(e.id))
                on = bottomPanelOn(e);
        if (unit->isHidden() == on) {
            unit->setVisible(on);
            changed = true;
        }
        if (auto* sep = unit->findChild<QLabel*>(QStringLiteral("bottomSep"),
                                                 Qt::FindDirectChildrenOnly)) {
            const bool sepOn = on && anyBefore;
            if (sep->isHidden() == sepOn) {
                sep->setVisible(sepOn);
                changed = true;
            }
        }
        if (on)
            anyBefore = true;
    }
    return changed;
}

} // namespace

namespace {

// Build 831 (operator, 27.11: "I do not see that element, yet it is counted
// -- count only what is shown on the bar now"): a status bar block counts as
// shown only if it is really on screen and has something to show -- a label
// with text or a picture inside it (the PA stack, for one, can stand there
// with all its rows hidden or empty).
bool statusBlockShown(const QWidget* w)
{
    if (!w || !w->isVisible() || w->width() <= 0)
        return false;
    if (const auto* l = qobject_cast<const QLabel*>(w))
        return !l->text().trimmed().isEmpty() || !l->pixmap().isNull();
    for (const QLabel* l : w->findChildren<QLabel*>()) {
        if (!l->isVisibleTo(w))
            continue;
        if (!l->text().trimmed().isEmpty() || !l->pixmap().isNull())
            return true;
    }
    if (const auto* b = qobject_cast<const QAbstractButton*>(w))
        return !b->text().trimmed().isEmpty() || !b->icon().isNull();
    return false;
}

} // namespace

// ANAN fork build 823 (operator, 27.11): the Bottom Panel elements' order,
// visibility and separators (View > Appearance > Bottom Panel).
void MainWindow::applyBottomPanelLayout()
{
    if (!m_bottomLeftGroup || !m_bottomRightGroup)
        return;
    // Build 832: the left elements (order, visibility, separators, which of
    // them stand left of the station name and which jump past it) are laid
    // out by layoutBottomCenter() below, with the station name.
    bool changed = false;
    // Right: before the group stand GPS (its separator after it, set by the
    // GPS code), PA, TGXL / PGXL (each with its separator before it).
    // Build 826 (operator, 27.11: "the first element on the right must start
    // with a separator"): it always does, unless GPS's own separator is
    // already the last thing before the group (no PA / TGXL / PGXL after it).
    // Build 831: only what is shown on the bar now counts.
    auto shown = [](const QWidget* w) { return statusBlockShown(w); };
    const bool gpsSepLast = shown(m_gpsSeparator) && !shown(m_paStack)
                            && !shown(m_tgxlContainer) && !shown(m_pgxlContainer);
    const bool before = !gpsSepLast;
    if (layoutBottomGroup(m_bottomRightGroup, "BottomPanelRightOrder",
                          kBottomRightElements, before))
        changed = true;
    // Build 848: the right group's end separator, while any of its units shows.
    if (auto* rightEndSep = m_bottomRightGroup->findChild<QLabel*>(
            QStringLiteral("bottomRightEndSep"), Qt::FindDirectChildrenOnly)) {
        bool anyOn = false;
        for (const auto& e : kBottomRightElements)
            if (bottomPanelOn(e))
                anyOn = true;
        if (rightEndSep->isHidden() == anyOn) {
            rightEndSep->setVisible(anyOn);
            changed = true;
        }
    }
    // Build 830: the right section starts with a separator whatever comes
    // first -- GPS and PA have none of their own (TGXL / PGXL and the group's
    // units do), so the section's leading separator shows before them.
    if (auto* startSep = m_statusBarContainer
            ? m_statusBarContainer->findChild<QLabel*>(QStringLiteral("bottomRightStartSep"))
            : nullptr) {
        const bool need = shown(m_gpsStatusButton) || shown(m_paStack);
        if (startSep->isHidden() == need) {
            startSep->setVisible(need);
            changed = true;
        }
    }
    if (changed)
        updateStatusBarMinimumWidth();
    layoutBottomCenter();
}

// ANAN fork build 832 (operator, 27.11): "the station name always stands in
// the centre of the whole bar and does not move. If the left elements have
// no room -- when one is switched on or the window gets narrower -- they jump
// past the station name. If the window gets too narrow for all the elements,
// the resize stops."
//  - The station name is not in the bar's layout: it is placed at the centre
//    of the bar here.
//  - The left elements, in their order, stand left of it as far as they fit
//    (each with its separator, the group ending with one, build 827); the
//    rest go to the overflow group just right of the name (separators
//    between them).
//  - The window's minimum width is the narrowest bar on which some split of
//    the elements fits with the name centred (m_bottomMinWidth, used by
//    updateStatusBarMinimumWidth).
// Called from applyBottomPanelLayout (every 250 ms and on a change), on a
// resize of the bar and when the name's text changes.
void MainWindow::layoutBottomCenter()
{
    if (!m_statusBarContainer || !m_bottomLeftGroup || !m_bottomOverflowGroup
        || !m_stationNickLabel || !m_statusMessageLabel)
        return;
    auto* bar = qobject_cast<QBoxLayout*>(m_statusBarContainer->layout());
    auto* leftLay = qobject_cast<QBoxLayout*>(m_bottomLeftGroup->layout());
    auto* overLay = qobject_cast<QBoxLayout*>(m_bottomOverflowGroup->layout());
    if (!bar || !leftLay || !overLay)
        return;
    const int barW = m_statusBarContainer->width();
    const int barH = m_statusBarContainer->height();
    const int sp = bar->spacing();
    auto* endSep = m_bottomLeftGroup->findChild<QLabel*>(QStringLiteral("bottomLeftEndSep"),
                                                         Qt::FindDirectChildrenOnly);
    // Build 847 (operator, 27.11: "it jumped past the station name, but has
    // no separator on the left nor the right"): the elements past the name
    // start with their separator and end with one, as the left group does.
    auto* overEndSep = m_bottomOverflowGroup->findChild<QLabel*>(
        QStringLiteral("bottomOverflowEndSep"), Qt::FindDirectChildrenOnly);
    const int overEndW = overEndSep ? overEndSep->sizeHint().width() : 0;

    // The left elements in their order.
    struct LeftUnit {
        QWidget* w;
        QLabel* sep;
        bool on;
        int wide;    // with its separator
        int sepW;    // its separator and the gap after it
    };
    QList<LeftUnit> units;
    for (const QString& id : bottomPanelOrder("BottomPanelLeftOrder", kBottomLeftElements)) {
        auto* w = m_statusBarContainer->findChild<QWidget*>(QStringLiteral("bottomUnit_") + id);
        if (!w)
            continue;
        bool on = false;
        for (const auto& e : kBottomLeftElements)
            if (id == QLatin1String(e.id))
                on = bottomPanelOn(e);
        auto* sep = w->findChild<QLabel*>(QStringLiteral("bottomSep"), Qt::FindDirectChildrenOnly);
        const int sepW = sep ? sep->sizeHint().width() + sp : 0;
        int wide = w->sizeHint().width();
        if (sep && sep->isHidden())
            wide += sepW;
        units.append({w, sep, on, wide, sepW});
    }
    QList<int> vis;
    for (int i = 0; i < units.size(); ++i)
        if (units[i].on)
            vis.append(i);
    const int n = int(vis.size());
    const int endW = endSep ? endSep->sizeHint().width() : 0;
    // Width of the left group holding the first p shown elements.
    auto leftW = [&units, &vis, sp, endW](int p) {
        if (p <= 0)
            return 0;
        int w = 0;
        for (int i = 0; i < p; ++i)
            w += units[vis[i]].wide;
        return w + sp * (p - 1) + sp + endW;
    };
    // Width of the overflow group holding the rest (build 847: each with its
    // separator, and the group's end separator).
    auto overW = [&units, &vis, sp, n, overEndW](int p) {
        if (p >= n)
            return 0;
        int w = 0;
        for (int i = p; i < n; ++i)
            w += units[vis[i]].wide;
        return w + sp * (n - p - 1) + sp + overEndW;
    };

    // Where the left group starts (after the band stack icon) and where the
    // right section starts (its first widget really on the bar).
    const int leftStart = m_bottomLeftGroup->x();
    int rightStart = barW - bar->contentsMargins().right();
    const int msgIdx = bar->indexOf(m_statusMessageLabel);
    for (int i = msgIdx + 1; i >= 1 && i < bar->count(); ++i) {
        QWidget* w = bar->itemAt(i)->widget();
        if (w && w->isVisibleTo(m_statusBarContainer) && w->width() > 0)
            rightStart = std::min(rightStart, w->x());
    }
    const int rightNeed = barW - rightStart;

    const bool stationOn = !m_stationNickLabel->isHidden();
    const int sw = stationOn ? m_stationNickLabel->minimumWidth() : 0;
    const int sh = m_stationNickLabel->minimumHeight() > 0 ? m_stationNickLabel->minimumHeight()
                                                           : m_stationNickLabel->sizeHint().height();
    const int nameGap = stationOn ? sp : 0;
    const int x0 = (barW - sw) / 2;

    // As many as fit left of the name; the rest jump past it.
    int p = n;
    while (p > 0 && leftStart + leftW(p) + sp > x0)
        --p;

    // The narrowest bar on which some split fits with the name centred.
    int minW = 0;
    for (int q = 0; q <= n; ++q) {
        const int leftNeed = leftStart + leftW(q) + sp;
        const int rightSide = nameGap + overW(q) + (q < n ? sp : 0) + rightNeed;
        const int w = sw + 2 * std::max(leftNeed, rightSide);
        if (q == 0 || w < minW)
            minW = w;
    }

    // Place the elements: shown ones left of the name, then the hidden ones
    // (in the left group, before its end separator); the rest in the
    // overflow group.
    QList<QWidget*> leftOrder;
    QList<QWidget*> overOrder;
    for (int i = 0; i < p; ++i)
        leftOrder.append(units[vis[i]].w);
    for (const LeftUnit& u : units)
        if (!u.on)
            leftOrder.append(u.w);
    for (int i = p; i < n; ++i)
        overOrder.append(units[vis[i]].w);
    bool moved = false;
    for (int i = 0; i < leftOrder.size(); ++i) {
        QWidget* w = leftOrder[i];
        if (w->parentWidget() != m_bottomLeftGroup) {
            overLay->removeWidget(w);
            w->setParent(m_bottomLeftGroup);
            leftLay->insertWidget(i, w);
            moved = true;
        } else if (leftLay->indexOf(w) != i) {
            leftLay->removeWidget(w);
            leftLay->insertWidget(i, w);
            moved = true;
        }
    }
    for (int i = 0; i < overOrder.size(); ++i) {
        QWidget* w = overOrder[i];
        if (w->parentWidget() != m_bottomOverflowGroup) {
            leftLay->removeWidget(w);
            w->setParent(m_bottomOverflowGroup);
            overLay->insertWidget(i, w);
            moved = true;
        } else if (overLay->indexOf(w) != i) {
            overLay->removeWidget(w);
            overLay->insertWidget(i, w);
            moved = true;
        }
    }
    // Visibility and separators (setParent hides a widget: always re-set).
    for (const LeftUnit& u : units) {
        if (u.w->isHidden() == u.on)
            u.w->setVisible(u.on);
    }
    for (int i = 0; i < n; ++i) {
        const LeftUnit& u = units[vis[i]];
        const bool sepOn = true;   // build 847: past the name too, the first included
        if (u.sep && u.sep->isHidden() == sepOn)
            u.sep->setVisible(sepOn);
    }
    if (endSep && endSep->isHidden() == (p > 0))
        endSep->setVisible(p > 0);
    if (overEndSep && overEndSep->isHidden() == (p < n))
        overEndSep->setVisible(p < n);

    // The status message has the room between the left group and the name.
    const int msgMax = std::max(0, x0 - 2 * sp - (leftStart + leftW(p)));
    if (m_statusMessageLabel->maximumWidth() != msgMax)
        m_statusMessageLabel->setMaximumWidth(msgMax);

    // The name at the centre, the overflow just right of it.
    if (stationOn) {
        const QRect r(x0, (barH - sh) / 2, sw, sh);
        if (m_stationNickLabel->geometry() != r)
            m_stationNickLabel->setGeometry(r);
        m_stationNickLabel->raise();
    }
    const bool overOn = p < n;
    if (overOn) {
        const QSize hint = m_bottomOverflowGroup->sizeHint();
        const QRect r(x0 + sw + nameGap, (barH - hint.height()) / 2, hint.width(), hint.height());
        if (m_bottomOverflowGroup->geometry() != r)
            m_bottomOverflowGroup->setGeometry(r);
        m_bottomOverflowGroup->raise();
    }
    if (m_bottomOverflowGroup->isHidden() == overOn)
        m_bottomOverflowGroup->setVisible(overOn);

    if (moved || minW != m_bottomMinWidth) {
        m_bottomMinWidth = minW;
        updateStatusBarMinimumWidth();
    }
}

// Build 823: an element switched on in Appearance goes to the end of the left
// group / the start of the right one; the order is saved.
// ANAN fork build 987 (operator, 05.12: "make the Appearance window's
// settings remembered and applied separately for the Micron"). The settings
// the View > Appearance window writes (below) keep their names -- every
// reader works as before -- and hold the set of the radio connected last:
// "Micron" for a Micron-TRX, "Default" for every other radio. On a connect of
// the other kind the live values are stored under
// "AppearanceProfile<set>_<key>" (a key not set is stored as not set) and
// that kind's stored set is put in their place; the first time a set is
// needed it starts as a copy of the other. AppSettings
// "AppearanceProfileActive" says which set the live values are.
namespace {
const char* const kAppearanceProfileKeys[] = {
    // Meters
    "SMeterPhotoFace", "SMeterShowSwr",
    // Title Bar
    "TitleBarSimplePowerButton", "ShowTwoSidePanels", "ShowAppletsWhenMinimized", "ShowSwlButton",
    // Bottom Panel (the elements and their order)
    "BottomPanelShowAntenna", "BottomPanelShowTx", "BottomPanelShowAttenuators",
    "BottomPanelFastAeDsp", "BottomPanelShowDithRand", "BottomPanelShowHamBands",
    "BottomPanelShowSwlBands", "BottomPanelShowModes", "BottomPanelShowAeDspPresets",
    "BottomPanelShowStationName", "BottomPanelShowCpu", "BottomPanelShowUtc",
    "BottomPanelLeftOrder", "BottomPanelRightOrder",
    // Panadapter
    "PanJumpFromEdgePct", "PanJumpFromEnd", "PanZoomCorner", "PanSliceOnBottom",
};
} // namespace

void MainWindow::switchAppearanceProfile()
{
    auto& st = AppSettings::instance();
    const QString want = anan::AnanUiState::instance().micronFullSpan
        ? QStringLiteral("Micron") : QStringLiteral("Default");
    const QString cur = st.value(QStringLiteral("AppearanceProfileActive"),
                                 QStringLiteral("Default")).toString();
    if (cur == want)
        return;
    const QString curPrefix = QStringLiteral("AppearanceProfile%1_").arg(cur);
    const QString wantPrefix = QStringLiteral("AppearanceProfile%1_").arg(want);
    const QString wantSavedKey = QStringLiteral("AppearanceProfile%1Saved").arg(want);
    const bool wantSaved = st.value(wantSavedKey, QStringLiteral("False")).toString()
                           == QLatin1String("True");
    for (const char* k : kAppearanceProfileKeys) {
        const QString key = QString::fromLatin1(k);
        if (st.contains(key))
            st.setValue(curPrefix + key, st.value(key));
        else
            st.remove(curPrefix + key);
    }
    st.setValue(QStringLiteral("AppearanceProfile%1Saved").arg(cur), QStringLiteral("True"));
    if (wantSaved) {
        for (const char* k : kAppearanceProfileKeys) {
            const QString key = QString::fromLatin1(k);
            if (st.contains(wantPrefix + key))
                st.setValue(key, st.value(wantPrefix + key));
            else
                st.remove(key);
        }
    }
    st.setValue(QStringLiteral("AppearanceProfileActive"), want);
    st.save();
    qInfo() << "Appearance: the" << want << "set in place of the" << cur << "set"
            << (wantSaved ? "" : "(first use: a copy of it)");
    if (wantSaved)
        applyAppearanceSettings();
}

// Build 987: what the Appearance window's controls do on a change, for every
// setting at once (after a set swap).
void MainWindow::applyAppearanceSettings()
{
    auto& st = AppSettings::instance();
    auto isTrue = [&st](const char* key, bool def) {
        return st.value(QString::fromLatin1(key), def ? QStringLiteral("True") : QStringLiteral("False"))
                   .toString() == QLatin1String("True");
    };
    // An open Appearance window shows the other set: closed (reopened, it
    // reads this one).
    if (auto* dlg = findChild<QDialog*>(QStringLiteral("appearanceDialog")))
        dlg->close();
    // Meters
    if (m_appletPanel) {
        m_appletPanel->setVintageMeter(isTrue("SMeterPhotoFace", false));
        if (m_appletPanel->sMeterWidget())
            m_appletPanel->sMeterWidget()->setShowSwrReadout(isTrue("SMeterShowSwr", false));
    }
    // Title Bar
    RadioTab::setSimplePower(isTrue("TitleBarSimplePowerButton", false));
    if (m_titleBar && m_titleBar->radioTabBar())
        m_titleBar->radioTabBar()->applySimplePower();
    if (!dualPanelsAllowed()) {
        if (m_dualPanelsActive)
            setDualPanels(false, /*persist=*/false);
    } else if (!m_dualPanelsActive && isTrue("AppletPanelDual", false)) {
        bool floating = false, dockedLeft = false, visible = false;
        appletPanelState(&floating, &dockedLeft, &visible);
        setDualPanels(true, /*persist=*/false);
        applyAppletPanelState(false, dockedLeft, true);
    }
    updateDualTitleBar();
    {
        const bool swl = isTrue("ShowSwlButton", false);
        BandSettings::setSwlEnabled(swl);
        if (m_panStack) {
            for (auto* applet : m_panStack->allApplets()) {
                if (applet && applet->spectrumWidget() && applet->spectrumWidget()->overlayMenu())
                    applet->spectrumWidget()->overlayMenu()->setSwlButtonShown(swl);
            }
        }
        if (m_appletPanel && m_appletPanel->bandApplet())
            m_appletPanel->bandApplet()->setSwlButtonShown(swl);
    }
    // Bottom Panel
    BandSettings::setSwlBottomEnabled(isTrue("BottomPanelShowSwlBands", false));
    applyBottomPanelLayout();
    if (m_stationNickLabel) {
        m_stationNickLabel->setVisible(isTrue("BottomPanelShowStationName", true));
        updateStatusBarMinimumWidth();
    }
    // Panadapter (Jump From Edge / From The End are read where they act)
    SpectrumWidget::setZoomCorner(st.value(QStringLiteral("PanZoomCorner"), 0).toInt() != 0 ? 2 : 0);
    for (SpectrumWidget* sw : findChildren<SpectrumWidget*>())
        sw->applyZoomCorner();
    PanadapterApplet::setSliceOnBottom(isTrue("PanSliceOnBottom", false));
    if (m_panStack) {
        for (PanadapterApplet* pa : m_panStack->allApplets())
            pa->relayoutHeader();
    }
}

void MainWindow::setBottomPanelElement(const QString& id, bool on)
{
    auto& st = AppSettings::instance();
    if (id == QLatin1String("swl"))
        BandSettings::setSwlBottomEnabled(on);   // build 951: the broadcast bands' memory
    for (const auto& e : kBottomLeftElements) {
        if (id != QLatin1String(e.id))
            continue;
        st.setValue(QString::fromLatin1(e.key), on ? QStringLiteral("True") : QStringLiteral("False"));
        if (on) {
            QStringList order = bottomPanelOrder("BottomPanelLeftOrder", kBottomLeftElements);
            order.removeAll(id);
            order.append(id);
            st.setValue(QStringLiteral("BottomPanelLeftOrder"), order.join(QLatin1Char(',')));
        }
    }
    for (const auto& e : kBottomRightElements) {
        if (id != QLatin1String(e.id))
            continue;
        st.setValue(QString::fromLatin1(e.key), on ? QStringLiteral("True") : QStringLiteral("False"));
        if (on) {
            QStringList order = bottomPanelOrder("BottomPanelRightOrder", kBottomRightElements);
            order.removeAll(id);
            order.prepend(id);
            st.setValue(QStringLiteral("BottomPanelRightOrder"), order.join(QLatin1Char(',')));
        }
    }
    applyBottomPanelLayout();
}

// ANAN fork build 978 (operator, 04.12: "Appearance > Bottom Panel > Show
// AetherDSP Presets: on the bottom bar, as the band buttons, a top row AeR1
// AeR2 AeR3 AeR4 and a bottom row AeT1 AeT2 AeT3 AeT4. A press activates the
// preset of the Aetherial DSP for the receive or the transmit side. A preset
// is saved from the right-click: a small Save button, the current settings
// are stored. The buttons are mutually exclusive in each group, but all of
// them can be off, and then the separately remembered settings apply -- the
// ones the program keeps at exit now").
//
// AppSettings: AetherDspPreset{R,T}{1..4} -- a slot, the chain as the
// AetherRX / AetherTX profile libraries keep it (compact JSON);
// AetherDspPresetActive{R,T} -- the lit slot, 0 for none;
// AetherDspPresetBase{R,T} -- the operator's own chain, captured when a
// preset is switched on from none and given back when the lit one is pressed
// again (all off). A preset applied is the live chain: the AetherRX / AetherTX
// windows show and edit it, and it is what the program keeps at exit; the
// base stays apart until the group goes back to none.
namespace {
QString aeDspSlotKey(bool tx, int slot)
{
    return QStringLiteral("AetherDspPreset%1%2").arg(tx ? QLatin1Char('T') : QLatin1Char('R')).arg(slot);
}
QString aeDspActiveKey(bool tx)
{
    return QStringLiteral("AetherDspPresetActive%1").arg(tx ? QLatin1Char('T') : QLatin1Char('R'));
}
QString aeDspBaseKey(bool tx)
{
    return QStringLiteral("AetherDspPresetBase%1").arg(tx ? QLatin1Char('T') : QLatin1Char('R'));
}
QJsonObject aeDspRead(const QString& key)
{
    const QString text = AppSettings::instance().value(key, QString()).toString();
    if (text.isEmpty())
        return {};
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8());
    return doc.isObject() ? doc.object() : QJsonObject();
}
void aeDspWrite(const QString& key, const QJsonObject& o)
{
    AppSettings::instance().setValue(
        key, QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
}
QString aeDspName(bool tx, int slot)
{
    return QStringLiteral("Ae%1%2").arg(tx ? QLatin1Char('T') : QLatin1Char('R')).arg(slot);
}
// ANAN fork build 1000 (operator, 06.12): build 999 (AeT = the Mic applet's
// profiles, the transmitter only; the EQ applet's receive side in AeR) is
// for the RZ3QS branch only -- the FreeDV text field reading RZ3QS. For
// everybody else AeT / AeR and the Mic profiles are as before 999.
bool aeRz3qsBranch()
{
    return fdv::FdvState::instance().callsign == QLatin1String("RZ3QS");
}
} // namespace

QJsonObject MainWindow::aeDspCapture(bool tx) const
{
    if (!m_audio)
        return {};
    if (tx)
        return ChannelStripPresets::captureTxJson(m_audio);
    QJsonObject o = AetherRxProfiles::captureCurrent(m_audio);
    // ANAN fork build 1004 (operator, 06.12: "AeRX profiles keep all the
    // filter widths of all the receivers for all the modes"): the per-mode
    // passband memory of every receiver (Hl2Backend), for everybody.
    if (auto* hl2 = dynamic_cast<hl2::Hl2Backend*>(m_radioModel.backend())) {
        const QJsonObject filters = hl2->modeFilterMemory();
        if (!filters.isEmpty())
            o[QStringLiteral("modeFilters")] = filters;
    }
    if (!aeRz3qsBranch())
        return o;   // build 1000: as before 999
    // ANAN fork build 999 (operator, 06.12: "the receive things the profiles
    // kept, move to the AeRX profiles"): the 8-band EQ applet's receive side
    // (it was in the Mic applet's profiles until now).
    const EqualizerModel::State s = m_radioModel.equalizerModel().state();
    QJsonObject g;
    g[QStringLiteral("enabled")] = s.rxEnabled;
    QJsonArray bands;
    for (int v : s.rxBands)
        bands.append(v);
    g[QStringLiteral("bands")] = bands;
    o[QStringLiteral("graphicRx")] = g;
    return o;
}

void MainWindow::aeDspApply(bool tx, const QJsonObject& chain)
{
    if (!m_audio || chain.isEmpty())
        return;
    if (tx) {
        ChannelStripPresets::applyTxJson(m_audio, chain);
        if (m_aetherialStrip)
            m_aetherialStrip->refreshAfterProfile();
    } else {
        AetherRxProfiles::applyJson(m_audio, chain);
        // Build 1004: the per-mode passbands of every receiver -- the
        // preset's on activation, the normal ones (the base) on deactivation.
        // A preset saved before 1004 has none: the passbands stay.
        if (chain.value(QStringLiteral("modeFilters")).isObject()) {
            if (auto* hl2 = dynamic_cast<hl2::Hl2Backend*>(m_radioModel.backend()))
                hl2->applyModeFilterMemory(chain.value(QStringLiteral("modeFilters")).toObject());
        }
        // Build 999: the 8-band EQ applet's receive side, when the preset
        // holds it (one saved before 999 does not: the EQ stays as it is).
        if (aeRz3qsBranch() && chain.value(QStringLiteral("graphicRx")).isObject()) {
            const QJsonObject g = chain.value(QStringLiteral("graphicRx")).toObject();
            auto& model = m_radioModel.equalizerModel();
            EqualizerModel::State s = model.state();
            s.rxEnabled = g.value(QStringLiteral("enabled")).toBool(s.rxEnabled);
            const QJsonArray bands = g.value(QStringLiteral("bands")).toArray();
            for (int i = 0; i < EqualizerModel::BandCount && i < bands.size(); ++i)
                s.rxBands[static_cast<size_t>(i)] = bands.at(i).toInt(s.rxBands[static_cast<size_t>(i)]);
            model.restoreState(s);
            applyGraphicEqToClientEq(false);
            if (m_radioModel.isConnected() && hostModulatesTxAudio() && !m_graphicEqFromRadio)
                EqualizerModel::savePersistedState(s);
        }
        if (m_rxDialog)
            m_rxDialog->refreshAfterProfile();
    }
    if (m_appletPanel && m_appletPanel->clientChainApplet())
        m_appletPanel->clientChainApplet()->refreshFromEngine();
}

void MainWindow::aeDspPresetClicked(bool tx, int slot)
{
    // ANAN fork build 999 (operator, 06.12): AeT1..AeT4 are the Mic applet's
    // profiles 1..4 of the current group (SSB / AM / FM / FDV), with only
    // the transmitter's settings; the applet applies, keeps the own settings
    // and lights its buttons (profilesChanged lights these). Build 1000: the
    // RZ3QS branch only.
    if (tx && aeRz3qsBranch()) {
        PhoneCwApplet* mic = m_appletPanel ? m_appletPanel->phoneCwApplet() : nullptr;
        if (!mic || mic->profileGroup().isEmpty()) {
            statusBar()->showMessage(tr("AeT%1: transmit profiles follow the transmitting receiver's "
                                        "mode (SSB, AM, FM, FDV) -- none now").arg(slot), 5000);
            aeDspPresetSyncButtons();
            return;
        }
        const bool wasLit = mic->litProfile() == slot;
        if (!wasLit && !mic->profileSaved(slot - 1)) {
            statusBar()->showMessage(tr("AeT%1 (%2) is empty: right-click it and Save to store the "
                                        "current transmit settings").arg(slot).arg(mic->profileGroup()),
                                     5000);
            aeDspPresetSyncButtons();
            return;
        }
        mic->profileClicked(slot - 1);
        statusBar()->showMessage(wasLit
            ? tr("AeT%1 off: the own transmit settings are back").arg(slot)
            : tr("AeT%1 (%2 profile %1) applied").arg(slot).arg(mic->profileGroup()), 3000);
        aeDspPresetSyncButtons();
        return;
    }
    auto& st = AppSettings::instance();
    const int active = st.value(aeDspActiveKey(tx), 0).toInt();
    if (slot == active) {
        // The lit one again: all off -- the operator's own chain back.
        const QJsonObject base = aeDspRead(aeDspBaseKey(tx));
        aeDspApply(tx, base);
        st.setValue(aeDspActiveKey(tx), 0);
        st.remove(aeDspBaseKey(tx));
        st.save();
        qInfo() << "AetherDSP preset:" << aeDspName(tx, slot) << "off, own settings back"
                << (base.isEmpty() ? "(none kept)" : "");
        statusBar()->showMessage(tr("%1 off: the own %2 settings are back")
                                     .arg(aeDspName(tx, slot), tx ? QStringLiteral("AetherTX")
                                                                 : QStringLiteral("AetherRX")),
                                 4000);
        aeDspPresetSyncButtons();
        return;
    }
    const QJsonObject chain = aeDspRead(aeDspSlotKey(tx, slot));
    if (chain.isEmpty()) {
        statusBar()->showMessage(tr("%1 is empty: right-click it and Save to store the current settings")
                                     .arg(aeDspName(tx, slot)),
                                 5000);
        aeDspPresetSyncButtons();
        return;
    }
    if (active == 0)
        aeDspWrite(aeDspBaseKey(tx), aeDspCapture(tx));   // the own chain, kept apart
    aeDspApply(tx, chain);
    st.setValue(aeDspActiveKey(tx), slot);
    st.save();
    qInfo() << "AetherDSP preset:" << aeDspName(tx, slot) << "applied";
    statusBar()->showMessage(tr("%1 applied").arg(aeDspName(tx, slot)), 3000);
    aeDspPresetSyncButtons();
}

void MainWindow::aeDspPresetSave(bool tx, int slot)
{
    // Build 999: AeT is the Mic applet's profile of the current group
    // (build 1000: the RZ3QS branch only).
    if (tx && aeRz3qsBranch()) {
        PhoneCwApplet* mic = m_appletPanel ? m_appletPanel->phoneCwApplet() : nullptr;
        if (!mic || mic->profileGroup().isEmpty()) {
            statusBar()->showMessage(tr("AeT%1: no transmit mode group now (SSB, AM, FM, FDV)")
                                         .arg(slot), 5000);
            return;
        }
        mic->profileSave(slot - 1);
        statusBar()->showMessage(tr("AeT%1 (%2 profile %1) saved").arg(slot).arg(mic->profileGroup()),
                                 3000);
        aeDspPresetSyncButtons();
        return;
    }
    const QJsonObject chain = aeDspCapture(tx);
    if (chain.isEmpty())
        return;
    aeDspWrite(aeDspSlotKey(tx, slot), chain);
    AppSettings::instance().save();
    qInfo() << "AetherDSP preset:" << aeDspName(tx, slot) << "saved";
    statusBar()->showMessage(tr("%1 saved").arg(aeDspName(tx, slot)), 3000);
    aeDspPresetSyncButtons();
}

void MainWindow::aeDspPresetSyncButtons()
{
    auto& st = AppSettings::instance();
    const bool micAeT = aeRz3qsBranch();   // build 1000
    for (int i = 0; i < m_aeDspPresetButtons.size(); ++i) {
        QPushButton* b = m_aeDspPresetButtons.at(i).data();
        if (!b)
            continue;
        const bool tx = i >= 4;
        const int slot = i % 4 + 1;
        bool lit = st.value(aeDspActiveKey(tx), 0).toInt() == slot;
        bool empty = st.value(aeDspSlotKey(tx, slot), QString()).toString().isEmpty();
        // Build 999: AeT = the Mic applet's profile of the current group.
        QString group;
        if (tx && micAeT) {
            PhoneCwApplet* mic = m_appletPanel ? m_appletPanel->phoneCwApplet() : nullptr;
            group = mic ? mic->profileGroup() : QString();
            lit = mic && mic->litProfile() == slot;
            empty = !mic || !mic->profileSaved(slot - 1);
        }
        if (b->isChecked() != lit) {
            const QSignalBlocker blocker(b);
            b->setChecked(lit);
        }
        const QString side = tx ? QStringLiteral("AetherTX") : QStringLiteral("AetherRX");
        if (tx && micAeT) {
            b->setToolTip(group.isEmpty()
                ? tr("Transmit profile %1 (= Profile %1 of the Mic applet): SSB, AM, FM or FDV on the "
                     "transmitting receiver").arg(slot)
                : empty
                ? tr("Transmit profile %1, %2 (= Profile %1 of the Mic applet) -- empty. Right-click: "
                     "Save the current transmit settings here.").arg(slot).arg(group)
                : tr("Transmit profile %1, %2 (= Profile %1 of the Mic applet). Click: apply (click "
                     "again: back to the own settings).\nRight-click: Save the current transmit "
                     "settings here.").arg(slot).arg(group));
        } else {
            b->setToolTip(empty
                ? tr("%1 preset %2 -- empty. Right-click: Save the current %1 settings here.")
                      .arg(side).arg(slot)
                : tr("%1 preset %2. Click: apply (click again: back to the own settings).\n"
                     "Right-click: Save the current %1 settings here.")
                      .arg(side).arg(slot));
        }
        if (b->property("aeDspEmpty").toBool() != empty) {
            b->setProperty("aeDspEmpty", empty);
            b->style()->unpolish(b);
            b->style()->polish(b);
        }
    }
}

namespace {

// "Gateware 75" on a radio that supplies a label, "4.2.20.41343" on one that
// does not. The caller never asks which family it is talking to — the word
// arrives from the backend, so a future Icom/Yaesu gets this for free.
QString statusBarVersionText(const QString& label, const QString& version)
{
    if (version.isEmpty() || label.isEmpty()) {
        return version;
    }
    return QStringLiteral("%1 %2").arg(label, version);
}

// Does the model string already name the maker? True when the model STARTS
// WITH the manufacturer's leading word, both reduced to letters and digits
// ("FLEX-8400M" yes, "IC-705" no). False for an empty manufacturer.
bool modelStringCarriesManufacturer(const QString& model, const QString& manufacturer)
{
    const auto reduce = [](const QString& s) {
        QString out;
        for (const QChar c : s) {
            if (c.isLetterOrNumber()) {
                out.append(c.toLower());
            }
        }
        return out;
    };

    const QString make = reduce(manufacturer);
    if (make.isEmpty()) {
        return true;   // nothing to show — treat as "already carried"
    }

    // The manufacturer's leading WORD, which is what a model string actually
    // repeats. A word ends at a non-letter or at a lower->upper case boundary,
    // so "FlexRadio" -> "flex" (which "FLEX-8400M" does start with, while
    // "flexradio" would not), "Hermes-Lite" -> "hermes", "Icom" -> "icom".
    QString leadingWord;
    bool previousWasLower = false;
    for (const QChar c : manufacturer) {
        if (!c.isLetter()) {
            if (!leadingWord.isEmpty()) {
                break;
            }
            continue;
        }
        if (previousWasLower && c.isUpper()) {
            break;
        }
        previousWasLower = c.isLower();
        leadingWord.append(c.toLower());
    }
    if (leadingWord.isEmpty()) {
        leadingWord = make;
    }

    return reduce(model).startsWith(leadingWord);
}

QString vfoFrequencyText(double mhz)
{
    const long long hz = static_cast<long long>(std::round(mhz * 1e6));
    return QString("%1.%2.%3")
        .arg(static_cast<int>(hz / 1000000))
        .arg(static_cast<int>((hz / 1000) % 1000), 3, 10, QChar('0'))
        .arg(static_cast<int>(hz % 1000), 3, 10, QChar('0'));
}

#ifdef HAVE_HIDAPI
// tmate2*DefaultAction helpers moved to MainWindow_Controllers.cpp (#3351 Phase 2a).
#endif

// Every enumerable id; the policy header derives the arrival list from it.
QList<QByteArray> enumeratedAudioDeviceIds(const QList<QAudioDevice>& devices)
{
    QList<QByteArray> ids;
    ids.reserve(devices.size());
    for (const QAudioDevice& device : devices)
        ids.append(device.id());
    return ids;
}

// Null when `id` is empty or not in `devices`.
QAudioDevice audioDeviceById(const QList<QAudioDevice>& devices,
                             const QByteArray& id)
{
    if (id.isEmpty())
        return {};
    for (const QAudioDevice& device : devices) {
        if (device.id() == id)
            return device;
    }
    return {};
}

bool sameAudioDeviceSelection(const QAudioDevice& lhs, const QAudioDevice& rhs)
{
    if (lhs.isNull() && rhs.isNull())
        return true;
    if (lhs.isNull() || rhs.isNull())
        return false;
    return lhs.id() == rhs.id();
}

// memoryRevealTargetMatches moved to MainWindow_Wiring.cpp (#3351 Phase 1d).

// flexWheelModeForAction / flexControlButtonAction moved to
// MainWindow_Controllers.cpp (#3351 Phase 1a) — only controller code calls them.


// panCountForLayoutId moved to MainWindowHelpers (#3351 Phase 1c).

// defaultPanLayoutForCount moved to MainWindow_Session.cpp (#3351 Phase 2c).


// xvtrPolicyBandsFrom / xvtrListSummary / xvtrForBandSummary moved to
// MainWindowHelpers (#3351 Phase 1d) — shared with MainWindow_Wiring.cpp.

// parseStatusHandle / streamStatusBelongsToUs  → core/StreamStatus.h

// logXvtrWaterfallDecision moved to MainWindow_Session.cpp (#3351 Phase 2c).

// quantizeIncrementalFollowDelta moved to MainWindow_Wiring.cpp (#3351 Phase 1d).

}  // namespace

// Pure formatting / parsing helpers formerly defined here as file-scope
// statics now live in MainWindowHelpers.{h,cpp} (#3351 Phase 0). Only
// helpers coupled to the mutable shortcut-lease state below remain.

bool MainWindow::isSameDiversityReceivePair(const SliceModel* slice,
                                            const SliceModel* other)
{
    if (!slice || !other || slice == other
        || !slice->diversity() || !other->diversity()) {
        return false;
    }

    const bool parentChildPair =
        (slice->isDiversityParent() && other->isDiversityChild())
        || (slice->isDiversityChild() && other->isDiversityParent());
    if (parentChildPair) {
        return true;
    }

    return !slice->panId().isEmpty() && slice->panId() == other->panId();
}

// ─── Shortcut guard (file-scope for use as std::function<bool()>) ───────────

static constexpr const char* kPaTempUnitSettingKey = "PaTempDisplayUnit";
// kCw*ActionId/Name constants moved to MainWindowHelpers.h (#3351 Phase 1a)
// — now shared with the MIDI/HID registries in MainWindow_Controllers.cpp.

// s_keyboardShortcutsEnabled / s_sliderShortcutLeaseActive definitions lives in MainWindow_Shortcuts.cpp (#3351 Phase 1c).

// isCwMomentaryActionId moved to MainWindow_Controllers.cpp (#3351 Phase 2a).

// Shortcut-state helpers (textInputCaptured/shortcutGuard/...) lives in MainWindow_Shortcuts.cpp (#3351 Phase 1c).
bool MainWindow::confirmClientSlotAvailability(const RadioInfo& info,
                                               QList<quint32>* disconnectHandles)
{
    if (disconnectHandles)
        disconnectHandles->clear();

    const auto clients = buildDisconnectClients(info);

    // When multiFLEX is disabled, any connected client blocks us — show the
    // Connected Stations dialog so the user can disconnect them first.
    if (!info.multiFlexEnabled && !clients.isEmpty()) {
        ConnectedStationsDialog::RadioMeta meta;
        meta.model    = info.model;
        meta.nickname = info.nickname;
        meta.callsign = info.callsign;

        QList<ConnectedStationsDialog::Client> sdClients;
        for (const auto& c : clients) {
            ConnectedStationsDialog::Client sc;
            sc.handle  = c.handle;
            sc.program = c.program;
            sc.station = c.station;
            sdClients.append(sc);
        }

        ConnectedStationsDialog dialog(meta, sdClients, this);
        if (dialog.exec() != QDialog::Accepted)
            return false;

        const quint32 handle = dialog.selectedHandle();
        if (handle == 0)
            return false;

        if (disconnectHandles)
            *disconnectHandles = {handle};
        return true;
    }

    const int maxSlices = RadioModel::maxSlicesForModel(info.model);
    if (clients.isEmpty() || clients.size() < maxSlices)
        return true;

    ClientDisconnectDialog dialog(clients, maxSlices, this);
    if (dialog.exec() != QDialog::Accepted)
        return false;

    if (disconnectHandles)
        *disconnectHandles = dialog.selectedHandles();
    return !dialog.selectedHandles().isEmpty();
}

bool MainWindow::confirmClientSlotAvailability(const WanRadioInfo& info,
                                               QList<quint32>* disconnectHandles)
{
    if (disconnectHandles)
        disconnectHandles->clear();

    const auto clients = buildDisconnectClients(info);

    // licensedClients == 1 means the radio's multiFLEX license allows only one
    // simultaneous client — effectively mf_enable=0 from the SmartLink perspective.
    // WanRadioInfo defaults to 1 when licensed_clients is absent from the SmartLink
    // response (older firmware, partial parse), so this gate is fail-safe: it blocks
    // rather than allows.  Log when we hit the default so field reports are diagnosable.
    if (info.licensedClients <= 1 && !clients.isEmpty()) {
        if (info.licensedClients == 1)
            qCWarning(lcGui) << "MainWindow: WAN licensedClients=1 (may be default) — "
                                "showing conflict dialog as a precaution";
        ConnectedStationsDialog::RadioMeta meta;
        meta.model    = info.model;
        meta.nickname = info.nickname;
        meta.callsign = info.callsign;

        QList<ConnectedStationsDialog::Client> sdClients;
        for (const auto& c : clients) {
            ConnectedStationsDialog::Client sc;
            sc.handle  = c.handle;
            sc.program = c.program;
            sc.station = c.station;
            sdClients.append(sc);
        }

        ConnectedStationsDialog dialog(meta, sdClients, this);
        if (dialog.exec() != QDialog::Accepted)
            return false;

        const quint32 handle = dialog.selectedHandle();
        if (handle == 0)
            return false;

        if (disconnectHandles)
            *disconnectHandles = {handle};
        return true;
    }

    const int maxSlices = RadioModel::maxSlicesForModel(info.model);
    if (clients.isEmpty() || clients.size() < maxSlices)
        return true;

    ClientDisconnectDialog dialog(clients, maxSlices, this);
    if (dialog.exec() != QDialog::Accepted)
        return false;

    if (disconnectHandles)
        *disconnectHandles = dialog.selectedHandles();
    return !dialog.selectedHandles().isEmpty();
}

bool MainWindow::sendWanRadioClientDisconnects(const QString& serial,
                                               const QList<quint32>& handles)
{
    if (!m_smartLink.isConnected()) {
        m_connPanel->setStatusText("SmartLink is not connected");
        statusBar()->showMessage("SmartLink is not connected.", 4000);
        return false;
    }

    if (serial.trimmed().isEmpty()) {
        m_connPanel->setStatusText("SmartLink radio serial unavailable");
        return false;
    }

    if (handles.isEmpty()) {
        m_connPanel->setStatusText("No remote clients to disconnect");
        return false;
    }

    m_smartLink.disconnectRadioClients(serial, handles);
    return true;
}

void MainWindow::disconnectWanRadioClients(const WanRadioInfo& info)
{
    const auto clients = buildDisconnectClients(info);
    if (clients.isEmpty()) {
        m_connPanel->setStatusText("No remote clients to disconnect");
        statusBar()->showMessage("No remote clients are currently reported for that radio.", 4000);
        return;
    }

    ClientDisconnectDialog dialog(clients,
                                  RadioModel::maxSlicesForModel(info.model),
                                  this,
                                  ClientDisconnectDialog::Mode::RemoteClientDisconnect);
    if (dialog.exec() != QDialog::Accepted)
        return;

    const QList<quint32> handles = dialog.selectedHandles();
    if (handles.isEmpty())
        return;

    if (sendWanRadioClientDisconnects(info.serial, handles)) {
        m_connPanel->setStatusText("Disconnect request sent");
        statusBar()->showMessage("Remote client disconnect request sent through SmartLink.", 4000);
    }
}

void MainWindow::showMultiFlexDialog()
{
    if (m_radioModel.isConnected()
        && !m_radioModel.backendCapabilities().hasMultiClientSessions) {
        return;
    }

    // A canon dialog that stays open beside the main window: raised if it is
    // already open, otherwise created. Closing it (Escape, Ctrl+W, the corner
    // button) destroys it, so each open starts fresh.
    if (!m_multiFlexDialog) {
        auto* dlg = new MultiFlexDialog(&m_radioModel, this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        connect(dlg, &MultiFlexDialog::disconnectClientRequested,
                this, &MainWindow::handleMultiFlexClientDisconnect);
        m_multiFlexDialog = dlg;
    }
    m_multiFlexDialog->show();
    m_multiFlexDialog->raise();
    m_multiFlexDialog->activateWindow();
}

void MainWindow::handleMultiFlexClientDisconnect(quint32 handle, const QString& displayName)
{
    if (handle == 0 || handle == m_radioModel.ourClientHandle())
        return;

    QString name = cleanClientDisplayText(displayName);
    if (name.isEmpty())
        name = QString("client 0x%1").arg(handle, 8, 16, QChar('0')).toUpper();

    if (m_radioModel.isWan()) {
        const QString serial = !m_pendingWanRadio.serial.isEmpty()
            ? m_pendingWanRadio.serial
            : m_radioModel.serial();
        if (sendWanRadioClientDisconnects(serial, {handle})) {
            m_connPanel->setStatusText("Disconnect request sent");
            statusBar()->showMessage(
                QString("SmartLink disconnect request sent for %1.").arg(name), 4000);
        }
        return;
    }

    if (m_radioModel.disconnectClient(handle))
        statusBar()->showMessage(QString("Disconnect request sent for %1.").arg(name), 4000);
}

void MainWindow::startWanRadioConnect(const WanRadioInfo& info, bool promptForClientSlots)
{
    QList<quint32> disconnectHandles;
    if (promptForClientSlots && !confirmClientSlotAvailability(info, &disconnectHandles)) {
        m_connPanel->setStatusText("Connection canceled");
        setPanadapterConnectionAnimation(false);
        return;
    }

    m_userDisconnected = false;
    m_radioModel.setKnownGuiClients(splitClientField(info.guiClientHandles),
                                    splitClientField(info.guiClientPrograms),
                                    splitClientField(info.guiClientStations),
                                    splitClientField(info.guiClientIps),
                                    splitClientField(info.guiClientHosts));
    m_radioModel.setPendingClientDisconnects(disconnectHandles);
    m_connPanel->setStatusText("Requesting SmartLink connection…");
    setPanadapterConnectionAnimation(true, "Connecting to remote radio…");
    // Store WAN radio info for when connect_ready arrives
    m_pendingWanRadio = info;

    // Pre-bind UDP socket for VITA-49 reception BEFORE requesting
    // connection, so we can pass our port to the SmartLink server.
    // The server tells the radio our public IP:port for UDP streaming.
    // SmartLink is a Flex service, so in practice this path only runs with a
    // PanadapterStream present -- but it dereferenced it bare, and "in practice"
    // is what the HL2 bring-up kept disproving. Decline instead of crashing.
    if (!m_radioModel.panStream()) {
        qWarning() << "MainWindow: WAN connect requested with no PanadapterStream"
                   << "— backend does not use VITA-49 transport";
        return;
    }
    quint16 udpPort = m_radioModel.panStream()->localPort();
    if (udpPort == 0) {
        // Not yet bound — start WAN early to get a port
        const quint16 radioUdpPort = static_cast<quint16>(
            info.publicUdpPort > 0 ? info.publicUdpPort : 4993);
        auto* ps = m_radioModel.panStream();
        QMetaObject::invokeMethod(ps, [ps, info, radioUdpPort]() {
            ps->startWan(QHostAddress(info.publicIp), radioUdpPort);
        }, Qt::BlockingQueuedConnection);
        udpPort = ps->localPort();
    }
    qDebug() << "MainWindow: pre-bound UDP port" << udpPort << "for WAN hole punch";
    auto requestSmartLinkConnect = [this, serial = info.serial, udpPort] {
        if (serial != m_pendingWanRadio.serial)
            return;
        m_smartLink.requestConnect(serial, udpPort);
    };
    if (!disconnectHandles.isEmpty()) {
        sendWanRadioClientDisconnects(info.serial, disconnectHandles);
        QTimer::singleShot(350, this, requestSmartLinkConnect);
    } else {
        requestSmartLinkConnect();
    }
}

void MainWindow::requestWanReconnect()
{
    if (m_userDisconnected || m_radioModel.isConnected()
            || m_pendingWanRadio.serial.isEmpty()) {
        m_wanReconnectTimer.stop();
        m_wanReconnectAttemptInProgress = false;
        return;
    }

    if (m_wanReconnectAttemptInProgress) {
        m_wanReconnectTimer.start();
        return;
    }

    m_connPanel->setStatusText("Reconnecting via SmartLink…");
    setPanadapterConnectionAnimation(true, "Reconnecting to remote radio…");
    m_wanReconnectAttemptInProgress = true;

    if (!m_smartLink.isConnected()) {
        m_smartLink.reconnect();
        m_wanReconnectTimer.start();
        return;
    }

    startWanRadioConnect(m_pendingWanRadio, false);
    m_wanReconnectTimer.start();
}

// Live RX leaves the shared sink while something plays audio back through it.
// The mute holds while ANY owner wants it: the QSO recorder, the PUDU monitor
// and a voice keyer preview are independent and can overlap, and the one that
// finishes first must not unmute under the others.
//
// Flex mutes by dropping PanadapterStream::pcmFrameReady; a seam backend has no
// such connection, so m_rxMutedForPlayback is what its relay consults.
void MainWindow::setRxPlaybackMute(const QString& owner, bool mute)
{
    const RxPlaybackMuteOwners::Edge edge = m_rxPlaybackMuters.set(owner, mute);
    if (edge == RxPlaybackMuteOwners::Edge::None)
        return;
    m_rxMutedForPlayback = m_rxPlaybackMuters.muted();
    if (edge == RxPlaybackMuteOwners::Edge::Mute) {
        disconnect(m_radioModel.panStream(), &PanadapterStream::pcmFrameReady,
                   m_audio, &AudioEngine::feedPcmFrame);
    } else {
        connect(m_radioModel.panStream(), &PanadapterStream::pcmFrameReady,
                m_audio, &AudioEngine::feedPcmFrame, Qt::UniqueConnection);
    }
}

void MainWindow::showForcedDisconnectDialog(bool wasWan,
                                            const RadioInfo& radioInfo,
                                            const WanRadioInfo& wanInfo)
{
    if (m_reconnectDlg) {
        QDialog* reconnectDialog = m_reconnectDlg;
        m_reconnectDlg = nullptr;
        reconnectDialog->close();
        reconnectDialog->deleteLater();
    }

    auto* dialog = new QDialog(this);
    m_reconnectDlg = dialog;
    dialog->setWindowTitle(tr("Radio Disconnected"));
    dialog->setModal(true);
    dialog->setWindowModality(Qt::ApplicationModal);
    dialog->setWindowFlags(dialog->windowFlags() & ~Qt::WindowContextHelpButtonHint);
    dialog->setFixedWidth(460);
    AetherSDR::ThemeManager::instance().applyStyleSheet(dialog, "QDialog { background: {{color.background.0}}; }"
        "QFrame#forcedDisconnectHeader {"
        "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0,"
        "    stop:0 #103626, stop:1 #10283a);"
        "  border-bottom: 1px solid {{color.accent}};"
        "}"
        "QLabel { color: {{color.text.primary}}; background: transparent; }"
        "QLabel#eyebrow { color: #40ff80; background: transparent; font-weight: bold; }"
        "QLabel#title { color: {{color.text.primary}}; background: transparent; font-size: 18px; font-weight: bold; }"
        "QLabel#body { color: {{color.text.primary}}; background: transparent; }"
        "QPushButton {"
        "  background: {{color.background.1}};"
        "  border: 1px solid {{color.background.2}};"
        "  border-radius: 3px;"
        "  color: {{color.text.primary}};"
        "  padding: 7px 16px;"
        "}"
        "QPushButton:hover { background: {{color.background.1}}; border-color: {{color.accent}}; }"
        "QPushButton#primaryButton {"
        "  background: {{color.accent}};"
        "  border-color: {{color.accent.bright}};"
        "  color: {{color.background.0}};"
        "  font-weight: bold;"
        "}"
        "QPushButton#primaryButton:hover { background: {{color.accent.bright}}; }");

    auto* outer = new QVBoxLayout(dialog);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* header = new QFrame(dialog);
    header->setObjectName("forcedDisconnectHeader");
    auto* headerLayout = new QVBoxLayout(header);
    headerLayout->setContentsMargins(18, 14, 18, 14);
    headerLayout->setSpacing(4);

    auto* eyebrow = new QLabel(tr("CONNECTION ENDED"), header);
    eyebrow->setObjectName("eyebrow");
    headerLayout->addWidget(eyebrow);

    auto* title = new QLabel(tr("Disconnected by another client"), header);
    title->setObjectName("title");
    headerLayout->addWidget(title);
    outer->addWidget(header);

    auto* content = new QWidget(dialog);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(18, 16, 18, 18);
    layout->setSpacing(14);

    auto* body = new QLabel(
        tr("Another client requested this AetherSDR session to disconnect. "
           "Automatic reconnect has been paused so the other operator can use the radio safely."),
        content);
    body->setObjectName("body");
    body->setWordWrap(true);
    layout->addWidget(body);

    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(10);

    auto* quit = new QPushButton(tr("Quit"), content);
    quit->setCursor(Qt::PointingHandCursor);
    quit->setMinimumHeight(34);
    buttons->addWidget(quit);

    auto* reconnect = new QPushButton(tr("Reconnect"), content);
    reconnect->setObjectName("primaryButton");
    reconnect->setCursor(Qt::PointingHandCursor);
    reconnect->setMinimumHeight(34);
    buttons->addWidget(reconnect);
    layout->addLayout(buttons);
    outer->addWidget(content);

    connect(dialog, &QObject::destroyed, this, [this, dialog] {
        if (m_reconnectDlg == dialog)
            m_reconnectDlg = nullptr;
    });

    connect(quit, &QPushButton::clicked, this, [this, dialog] {
        m_userDisconnected = true;
        if (m_reconnectDlg == dialog)
            m_reconnectDlg = nullptr;
        dialog->close();
        dialog->deleteLater();
        QApplication::quit();
    });

    connect(reconnect, &QPushButton::clicked, this, [this, dialog, wasWan, radioInfo, wanInfo] {
        if (m_reconnectDlg == dialog)
            m_reconnectDlg = nullptr;
        dialog->close();
        dialog->deleteLater();

        m_userDisconnected = false;
        m_connPanel->setStatusText("Reconnecting…");
        setPanadapterConnectionAnimation(true, "Reconnecting to radio…");

        QTimer::singleShot(300, this, [this, wasWan, radioInfo, wanInfo] {
            if (wasWan && !wanInfo.serial.isEmpty()) {
                startWanRadioConnect(wanInfo);
                return;
            }

            if (radioInfo.address.isNull()) {
                setPanadapterConnectionAnimation(false);
                m_connPanel->setStatusText("Select a radio to reconnect");
                showConnectionDialog();
                return;
            }

            if (refuseRadioHeldByOtherCopy(radioInfo, true))   // build 1068
                return;
            QList<quint32> disconnectHandles;
            if (!confirmClientSlotAvailability(radioInfo, &disconnectHandles)) {
                m_userDisconnected = true;
                m_connPanel->setStatusText("Connection canceled");
                setPanadapterConnectionAnimation(false);
                return;
            }

            m_radioModel.setPendingClientDisconnects(disconnectHandles);
            m_radioModel.connectToRadio(radioInfo);
        });
    });

    dialog->adjustSize();
    if (QScreen* screen = windowHandle() ? windowHandle()->screen() : QApplication::primaryScreen()) {
        const QRect area = screen->availableGeometry();
        dialog->move(area.center() - dialog->rect().center());
    }
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

namespace {
// One session at startup (#3445 Camp B: the multi-radio seam is this vector).
std::vector<std::unique_ptr<RadioSession>> makeInitialSessions()
{
    std::vector<std::unique_ptr<RadioSession>> sessions;
    sessions.push_back(std::make_unique<RadioSession>());
    sessions.front()->setSessionId(0);
    return sessions;
}
} // namespace

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
    , m_sessions(makeInitialSessions())
    , m_session(m_sessions.front().get())
    , m_radioModel(m_session->radioModel())
{
    m_splitQsySettings = AetherSDR::SplitQsySettings::load();
    // ANAN fork build 950: Appearance > Title Bar > Show SWL Button, before
    // the band panels and the Band applet are built (they read it).
    BandSettings::setSwlEnabled(AppSettings::instance()
                                    .value(QStringLiteral("ShowSwlButton"), QStringLiteral("False"))
                                    .toString() == QLatin1String("True"));
    // Build 951: Appearance > Bottom Panel > Show SWL Bands.
    BandSettings::setSwlBottomEnabled(AppSettings::instance()
                                          .value(QStringLiteral("BottomPanelShowSwlBands"),
                                                 QStringLiteral("False"))
                                          .toString() == QLatin1String("True"));

    // Status bar is the only top-level shell besides the spectrum / applet
    // rail / titlebar that the operator can directly retheme.  Declare its
    // container here — statusBar() lazy-creates the QStatusBar on first
    // call, so this is also the construction point.
    theme::setContainer(statusBar(), QStringLiteral("statusbar"));

    setWindowTitle(QString("AetherSDR v%1").arg(QCoreApplication::applicationVersion()));
    // ANAN fork build 1064: which copy this is (--profile NAME), in the task bar.
    if (const QString profile = AetherSDR::settingsProfileName(); !profile.isEmpty())
        setWindowTitle(windowTitle() + QStringLiteral(" [") + profile + QStringLiteral("]"));
    setWindowIcon(QIcon(":/icon.png"));
    setMinimumSize(1024, 400);
    resize(1400, 800);

    // Apply frameless flag before first show() so the window is created
    // without chrome from the start — avoids the flash + re-create that
    // setWindowFlags() after show would cause (#framleess via View menu).
    // Default ON: TitleBar provides drag, double-click-maximize, and the
    // min/max/close trio at the far right.  View → Frameless Window can
    // still toggle it off as an escape hatch.
    {
        auto& s = AppSettings::instance();
        // One-shot migration: existing installs have FramelessWindow=False
        // saved from when frameless was opt-in.  Force ON for the
        // transition so users see the new chrome by default; the View
        // menu toggle still lets them flip it off afterwards.
        if (!s.contains("FramelessMigratedV0823")) {
            s.setValue("FramelessWindow", "True");
            s.setValue("FramelessMigratedV0823", "True");
            s.save();
        }
        // Fork defaults (build 214, operator 08.11): once, every install takes
        // the operator's look (ForkDisplayDefaults.h). The Display panel keys
        // of each pan are removed, so the new defaults apply; the per-radio
        // FFT AVG / waterfall rate are overwritten when each pan is wired.
        if (!s.contains(QString::fromLatin1(ForkDisplayDefaults::kMigrationKey))) {
            static const char* const kKeys[] = {
                "DisplayFftFillAlpha", "DisplayFftFillColor", "DisplayFftLineColor",
                "DisplayFftLineWidth", "DisplayWfColorGain", "DisplayWfAutoBlackOffset",
                "DisplayNoiseFloorPosition", "DisplaySourceTraceSettings",
                "BackgroundOpacity", "BackgroundFillColor"};
            for (const char* key : kKeys) {
                const QString base = QString::fromLatin1(key);
                s.remove(base);
                for (int pan = 1; pan < 8; ++pan)
                    s.remove(QStringLiteral("%1_%2").arg(base).arg(pan));
            }
            // Receive: S-meter detector Average, no noise floor line.
            auto& ui = AetherSDR::anan::AnanUiState::instance();
            ui.setSMeterDetector(false);
            ui.setShowNoiseLine(false);
            s.setValue(QString::fromLatin1(ForkDisplayDefaults::kMigrationKey), QStringLiteral("True"));
            s.save();
            qCInfo(lcGui) << "Fork defaults (build 214): display settings set to the fork's defaults";
        }
        WindowChrome::configure(this,
            s.value("FramelessWindow", "True").toString() == "True");

        setAttribute(Qt::WA_TranslucentBackground, false);
        setAutoFillBackground(false);
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
                this, qOverload<>(&QWidget::update));
#ifdef Q_OS_WIN
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
                this, &MainWindow::applyWindowsFrameColor);
#endif

        // 8-axis edge resize in frameless mode; app-wide filter because
        // MainWindow's children are native windows (see FramelessResizer, #4827).
        // topMoveReserve = TitleBar::kHeight keeps the title bar's controls
        // clickable, so there is no top-edge resize (#4886). Stays installed;
        // it no-ops while a native frame or expanded client area is in use —
        // in practice only the Linux frameless fallback reaches it.
        FramelessResizer::install(this, 6, TitleBar::kHeight);

        // One-shot migration: collapse the legacy "CwDecodeOverlay" flat
        // key into the nested AppSettings["CwDecoder"] blob (#2417).  The
        // legacy key only encoded RX-side decode; the new blob also holds
        // the independent TX-side toggle.
        CwDecodeSettings::migrateLegacy();

        // One-shot migration: remove persisted per-slice audio mute state.
        // The radio does not persist audio_mute, so restoring it from
        // AppSettings caused Slice A to start muted on every reconnect.
        if (!s.contains("SliceAudioMutedMigratedV0999")) {
            // Cover A-H for FLEX-6700/M owners — the now-removed setter
            // computed QChar('A' + sliceId) for sliceId 0..7, so 8-slice
            // radios could have left up to eight orphan keys behind.
            for (const QChar letter : {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H'})
                s.remove(QString("SliceAudioMuted_%1").arg(letter));
            s.setValue("SliceAudioMutedMigratedV0999", "True");
            s.save();
        }

        // One-shot migration: remove the dead LastManualSquelchLevel key.
        // #4592 moved manual squelch memory onto SliceModel (radio-
        // authoritative — AGENTS.md "do NOT persist") and stopped writing
        // this key, but existing installs kept the orphaned row, which is
        // now operator-visible via --config list / the Settings Browser
        // (#4603) — maintainer-flagged on the #4604 review as an optional
        // cleanup.
        if (!s.contains("LastManualSquelchLevelMigratedV4604")) {
            s.remove("LastManualSquelchLevel");
            s.setValue("LastManualSquelchLevelMigratedV4604", "True");
            s.save();
        }
    }

    applyDarkTheme();

    // The Runtime Monitor's tick-lag meter measures THIS timer's cadence, so
    // the nominal interval it subtracts is pinned to the interval set here.
    static_assert(UiTickLagMeter::kNominalIntervalMs == 50.0,
                  "UiTickLagMeter::kNominalIntervalMs must match the perf heartbeat interval");
    m_uiTickLagMeter = std::make_unique<UiTickLagMeter>();
    // Precise, not the default coarse type: with the default, an idle GUI
    // thread on Windows 11 read the 50 ms heartbeat ~13 ms late on every tick
    // (measured on #5427), so the Overview's tick-lag card had a floor that was
    // timer scheduling, not event-loop load. The same timer drives
    // PerfTelemetry::recordUiHeartbeat(), whose stall detection tightens with it.
    m_perfHeartbeatTimer.setTimerType(Qt::PreciseTimer);
    m_perfHeartbeatTimer.setInterval(50);
    connect(&m_perfHeartbeatTimer, &QTimer::timeout, this, [this] {
        PerfTelemetry::instance().recordUiHeartbeat();
        m_uiTickLagMeter->tick();
    });
    m_perfHeartbeatTimer.start();

    // Audio worker thread (#502) — AudioEngine runs on its own thread so
    // audio processing never competes with paintEvent for main thread CPU.
    m_audioThread = new QThread(this);
    initReceivePresentationSync();

    m_audioThread->setObjectName("AudioEngine");
    m_audio = new AudioEngine;  // no parent — will be moved to thread
    m_audio->setRxBoost(
        AppSettings::instance().value("AudioBoost", "False").toString() == "True");
    m_audio->setRxOutputTrimDb(
        AppSettings::instance().value("RxOutputTrimDb", "0.0").toFloat());
    m_audio->setRxBufferCapMs(
        AppSettings::instance().value("AudioBufferMs", "100").toInt());
    // ANAN fork build 602: the PC output in WASAPI exclusive mode (Radio
    // Setup -> Audio, "Exclusive mode").
    m_audio->setRxExclusiveMode(
        AppSettings::instance().value("AudioRxExclusive", "False").toString() == "True");
    // Build 994: the receive pre-roll after a transmission and the Windows
    // shared-output sound card buffer (Radio Setup -> Audio).
    m_audio->setRxPostTxPrerollMs(
        AppSettings::instance().value("AudioPostTxPrerollMs", "0").toInt());
    m_audio->setRxDeviceBufferMs(
        AppSettings::instance().value("AudioDeviceBufferMs", "30").toInt());
    // Build 607/608: the PC sidetone / Quindar tone always go into an
    // exclusive output (the CW applet's checkbox of 607 removed, operator
    // 21.11: "too many buttons"; CWX has its own "PC sidetone for CWX").
    m_audio->moveToThread(m_audioThread);
    AetherSDR::startStreamThread(m_audioThread);   // High QoS; see AppActivity.h
    const auto updateAetherDspPolicy = [this](bool) {
        updateAetherDspModePolicy();
    };
    connect(m_audio, &AudioEngine::nr2EnabledChanged,
            this, updateAetherDspPolicy);
    connect(m_audio, &AudioEngine::nr4EnabledChanged,
            this, updateAetherDspPolicy);
    connect(m_audio, &AudioEngine::mnrEnabledChanged,
            this, updateAetherDspPolicy);
    connect(m_audio, &AudioEngine::dfnrEnabledChanged,
            this, updateAetherDspPolicy);
    connect(m_audio, &AudioEngine::rn2EnabledChanged,
            this, updateAetherDspPolicy);
    connect(m_audio, &AudioEngine::nvAfxEnabledChanged,
            this, updateAetherDspPolicy);
    // ANAN fork build 1119: a post-processing method switches off the own
    // method of every receiver (the engine does only the selected one's).
    const auto dropReceiversNr = [this](bool on) {
        if (on)
            ananDropAllReceiverNr();
    };
    connect(m_audio, &AudioEngine::nr4EnabledChanged, this, dropReceiversNr);
    connect(m_audio, &AudioEngine::mnrEnabledChanged, this, dropReceiversNr);
    connect(m_audio, &AudioEngine::rn2EnabledChanged, this, dropReceiversNr);
    connect(m_audio, &AudioEngine::nvAfxEnabledChanged, this, dropReceiversNr);
    // Start the CW-sidetone record pump on the audio thread (#2539): queued so
    // its QTimer is created + started on m_audio's thread after the move.
    QMetaObject::invokeMethod(m_audio, [ae = m_audio]() { ae->startCwRecordPump(); },
                              Qt::QueuedConnection);
    syncReceivePresentationDelaysToAudioEngine();
    setupAudioDeviceChangeMonitor();

    // QSO audio recorder (#1297) — lives on main thread, audio feeds are thread-safe
    m_qsoRecorder = new QsoRecorder(this);
    // During playback, block live RX audio from entering the buffer
    connect(m_qsoRecorder, &QsoRecorder::muteRxRequested, this, [this](bool mute) {
        setRxPlaybackMute(QStringLiteral("qso-recorder"), mute);
    });

    // A backend that demodulates in-process (ANAN) feeds the recorder over the
    // seam and never uses `remote_audio_rx`, so the PC Audio guard below must
    // not apply to it. Read live rather than cached. See QsoRecordStartPolicy.h.
    m_qsoRecorder->setBackendOwnsRxAudioProvider([this]() {
        auto* backend = m_radioModel.backend();
        return backend && backend->ownsRxAudio();
    });
    // Radio-Side recording needs a radio-side recorder to reach; where there is
    // none, this recorder records instead (recordsOnClient(),
    // QsoRecordStartPolicy.h). Read live, like the provider above. Radio Setup
    // dims Radio Side there and shows Client Side in effect.
    m_qsoRecorder->setRadioSideRecordingReachableProvider([this]() {
        return m_radioModel.radioSideRecordingReachable();
    });

    // A refused start (#4629). The recorder lives below the UI seam and can only
    // report the REASON — the wording is ours. Informational only, deliberately:
    // an "Enable PC Audio and record" action button would flip a setting the
    // operator turned off on purpose, which is the behaviour #1071 removed.
    connect(m_qsoRecorder, &QsoRecorder::recordingBlocked, this,
            [this](AetherSDR::RecordStartDecision reason) {
        if (reason == AetherSDR::RecordStartDecision::BlockedRecordingModeIsRadio) {
            // Unreachable from the GUI: every operator-facing path asks
            // QsoRecorder::recordsOnClientNow() and sends radio-side to
            // SliceModel without touching this recorder. Handled, not
            // swallowed, so a future caller that forgets to route is told
            // instead of leaving a stray header-only WAV.
            showRecorderNotice(QStringLiteral("recording-mode-is-radio"),
                tr("Radio Side Recording Is Selected"),
                tr("The radio is doing the recording, so the client recorder was "
                   "not started and no local file was created.\n\n"
                   "Switch to Client Side in Radio Settings → Recording if you "
                   "want the recording saved on this computer instead."));
            return;
        }
        if (reason != AetherSDR::RecordStartDecision::BlockedPcAudioDisabled)
            return;
        showRecorderNotice(QStringLiteral("pc-audio-disabled"),
            tr("PC Audio Required for Client-Side Recording"),
            tr("Client-Side recording captures the same RX audio stream that PC "
               "Audio uses, so it cannot record while PC Audio is off. No file "
               "was created.\n\n"
               "To record while still listening on the radio itself: enable PC "
               "Audio in the title bar, set master volume to 0, and check that "
               "Radio Settings → Receive → \"Mute local audio when "
               "remote\" is Disabled.\n\n"
               "Or switch to Radio Side recording in Radio Settings → "
               "Recording. That records on the radio and does not use PC Audio."));
    });

    // Recorder failures that were previously silent: the directory could not be
    // created, the file could not be opened, or the recording captured nothing
    // (#4629). These have been emitted since the feature shipped with NOTHING
    // connected to them, so every one of them reached the operator as a missing
    // or empty file and no explanation.
    connect(m_qsoRecorder, &QsoRecorder::recordingError, this,
            [this](const QString& error) {
        // One key for all recorder errors: auto-record's start/idle-stop cycle
        // can raise the zero-capture diagnostic once per over, and stacking a
        // modal per cycle would be worse than the silence it replaced.
        showRecorderNotice(QStringLiteral("recorder-error"),
                           tr("QSO Recording"), error);
    });

    // PUDU TX monitor — captures post-PooDoo TX int16 audio, plays
    // back through the RX sink so the user can hear what their chain
    // is producing without keying the radio.  Registered with
    // AudioEngine so its tap hook picks it up on the audio thread.
    // TX recording monitor — tapped post-final-limiter so a recording
    // captures EXACTLY what the radio is told to transmit (the int16
    // bytes that get packetised into VITA-49).  Drives the chain row's
    // ⏺ / ▶ buttons in both the docked Chain applet and the channel
    // strip.
    m_finalMonitor = new ClientPuduMonitor(this);
    m_audio->setTxFinalMonitor(m_finalMonitor);
    // AudioOutputRouter routes external playback sinks (post-DSP monitor, QSO
    // playback) to the selected output device, not the OS default (#3361). Each
    // registered sink is seeded now and on every device change (#3306). Queued
    // because outputDeviceChanged fires on the audio worker thread.
    m_outputRouter = new AudioOutputRouter(this);
    connect(m_audio, &AudioEngine::outputDeviceChanged, this, [this]() {
        m_outputRouter->setCurrentDevice(m_audio->outputDevice());
    }, Qt::QueuedConnection);
    m_outputRouter->setCurrentDevice(m_audio->outputDevice());
    m_outputRouter->addFollower(m_finalMonitor);
    m_outputRouter->addFollower(m_qsoRecorder);
    wireLocalVoiceKeyer();

    // Wire the Quindar tone coordinator (#2262).  TransmitModel needs
    // the DSP module (to drive intro/outro phases) and a TX-mode
    // getter for the phone-mode gate.  The getter indirection keeps
    // TransmitModel decoupled from RadioModel for test-build purposes.
    m_radioModel.transmitModel().setQuindarTone(m_audio->clientQuindarTone());
    m_radioModel.transmitModel().setTxModeGetter([this]() -> QString {
        for (auto* s : m_radioModel.slices()) {
            if (s && s->isTxSlice()) return s->mode();
        }
        return QString();
    });
    // QUIN chip flash via signal hop — see TransmitModel::quindarActiveChanged.
    // Strip is created lazily; the lambda checks for existence each fire so
    // we don't need to re-connect when the strip pops up.
    connect(&m_radioModel.transmitModel(),
            &TransmitModel::quindarActiveChanged,
            this, [this](bool active) {
        if (m_aetherialStrip) {
            if (auto* p = m_aetherialStrip->finalOutputPanel())
                p->setQuindarActive(active);
        }
    });
    connect(&m_radioModel, &RadioModel::interlockNotificationRequested,
            this, &MainWindow::showPanadapterInterlockNotification);
    // An automatic-gain arm request settled -- from the operator's click, the
    // backend's own connect-time restore, or a bridge verb. One handler for all
    // three, because the checkbox reading isArmed() back after its OWN click
    // covered exactly one of them (#5817).
    connect(&m_radioModel, &RadioModel::autoRfGainArmSettled,
            this, &MainWindow::onAutoRfGainArmSettled);
    // Goes on the panadapter as a transient card, NOT the status bar (#4649).
    // A QStatusBar temporary message hides every permanent widget for its whole
    // duration -- the TX indicator, PA temperature and supply voltage among
    // them -- so putting it there blanks exactly the telemetry an operator
    // wants while transmitting, at the one moment they are transmitting.
    // The status bar stays as a fallback for the case where no panadapter can
    // be resolved, so the warning is never simply dropped.
    connect(&m_radioModel, &RadioModel::txFilterBlockingAudio,
            this, [this](const QString& title, const QString& detail,
                         const QString& panId) {
                if (!panId.trimmed().isEmpty() && m_panStack) {
                    if (SpectrumWidget* sw = m_panStack->spectrum(panId.trimmed())) {
                        sw->showTxFilterNotification(title, detail, 8000);
                        return;
                    }
                }
                statusBar()->showMessage(title + QStringLiteral(" - ") + detail, 8000);
            });

    m_networkDiagnosticsHistory = new NetworkDiagnosticsHistory(&m_radioModel, m_audio, this);
    m_memoryHistory = std::make_unique<MemoryHistoryRing>();
    m_cpuHistory = std::make_unique<CpuHistoryRing>();
    connect(&m_radioModel, &RadioModel::digitalVoiceWaveformDegradationStarted,
            this, [this](const QString& message) {
        if (!message.isEmpty()) {
            statusBar()->showMessage(message, 10000);
        }
    });

    // Local CW sidetone for keying through RadioModel::sendCwKey/sendCwPaddle
    // (TCI, MIDI/HID/serial, keyboard key/paddle), which emit cwKeyDownChanged.
    // Not sendCwKeyEdge: the iambic keyer and CWX drive the gate themselves, and
    // an echo here would re-time it (#4976). Both ends are GUI-thread;
    // setCwKeyDown hands off to the audio thread via CwSidetoneGenerator's queue.
    connect(&m_radioModel, &RadioModel::cwKeyDownChanged,
            this, [this](bool down) {
        if (m_audio)
            m_audio->setCwKeyDown(down);   // keys audible + recorder sidetone
    });
    // Monitor owns a dedicated QAudioSink in pull mode — no
    // feedDecodedSpeech routing, no timer pacing.  Keeps playback
    // glitch-free on macOS/Windows where QTimer jitter was starving
    // the shared RX sink.
    // Live RX leaves the sink while the monitor is recording or playing, so the
    // user hears ONLY the captured PooDoo audio; setting the sink volume to 0
    // would mute that playback too.
    connect(m_finalMonitor, &ClientPuduMonitor::muteRxRequested,
            this, [this](bool mute) {
        setRxPlaybackMute(QStringLiteral("pudu-monitor"), mute);
    });

    // Band plan manager — must be created before buildMenuBar() which references it
    m_bandPlanMgr = new BandPlanManager(this);
    m_bandPlanMgr->loadPlans();
    // Build 223: the ANAN transmits only inside the plan's amateur bands.
    connect(m_bandPlanMgr, &BandPlanManager::planChanged, this, &MainWindow::pushTxBandsToBackend);

    // Before buildMenuBar(): Help → Check for Updates references the checker.
    wireUpdateChecker();

    buildMenuBar();
    buildUI();
    loadCenterLockSettings();
    registerShortcutActions();

    if (auto* wave = m_appletPanel ? m_appletPanel->waveApplet() : nullptr) {
        // Use the dedicated high-rate post-chain feeds (8 ms throttle,
        // one emit per audio callback) instead of the shared 25 ms
        // scopeSamplesReady so the applet's scroll tracks wall clock at
        // short time-window settings.  Each side-specific signal lacks
        // the tx flag, so the lambdas reintroduce it.
        connect(m_audio, &AudioEngine::txPostChainScopeReady,
                wave, [wave](const QByteArray& mono, int sr) {
            wave->appendScopeSamples(mono, sr, /*tx=*/true);
        }, Qt::QueuedConnection);
        connect(m_audio, &AudioEngine::rxPostChainScopeReady,
                wave, [wave](const QByteArray& mono, int sr) {
            wave->appendScopeSamples(mono, sr, /*tx=*/false);
        }, Qt::QueuedConnection);
        connect(m_audio, &AudioEngine::radioTransmittingChanged,
                wave, &WaveApplet::setTransmitting,
                Qt::QueuedConnection);
    }

    m_paTempUseFahrenheit =
        AppSettings::instance().value(kPaTempUnitSettingKey, "Fahrenheit").toString() != "Celsius";
    updatePaTempLabel();

    // DXCC spot coloring (#330)
    m_dxccProvider.loadCtyDat(":/cty.dat");
    {
        auto& s = AppSettings::instance();
        m_dxccProvider.setEnabled(s.value("IsDxccColoringEnabled", "False").toString() == "True");
        m_dxccProvider.colorNewDxcc = QColor(s.value("DxccColorNewEntity", "#FF3030").toString());
        m_dxccProvider.colorNewBand = QColor(s.value("DxccColorNewBand", "#FF8C00").toString());
        m_dxccProvider.colorNewMode = QColor(s.value("DxccColorNewMode", "#FFD700").toString());
        m_dxccProvider.colorWorked  = QColor(s.value("DxccColorWorked", "#606060").toString());
        const QString adifPath = s.value("DxccAdifFilePath", "").toString();
        if (!adifPath.isEmpty()) {
            m_dxccProvider.importAdifFile(adifPath);
            // Always watch the file so spot colours update automatically when
            // the user exports a new log — no manual reload step needed.
            m_dxccProvider.setAutoReload(true, adifPath);
        }
    }
    connect(&m_dxccProvider, &DxccColorProvider::importFinished,
            this, [this](int, int) { m_radioModel.spotModel().refresh(); });

    // Install event filter on the application to intercept Space PTT
    // before child widgets (buttons, combos) consume the key event.
    qApp->installEventFilter(this);

    // Ctrl+Shift+M toggle — keep this as the single real shortcut owner.
    // Registering the same chord on the menu action can make Qt report an
    // ambiguous shortcut on Windows, and the menu bar is hidden in minimal
    // mode anyway. Ctrl+M remains available for standard macOS Minimize.
    auto* minimalShortcut = new QShortcut(QKeySequence("Ctrl+Shift+M"), this);
    minimalShortcut->setContext(Qt::ApplicationShortcut);
    minimalShortcut->setAutoRepeat(false);
    connect(minimalShortcut, &QShortcut::activated,
            this, &MainWindow::toggleMinimalModeFromAction);
    connect(minimalShortcut, &QShortcut::activatedAmbiguously,
            this, &MainWindow::toggleMinimalModeFromAction);

    // Ctrl+Shift+A — starstruck easter egg: toggles pan-drag sound
    auto* starstruckShortcut = new QShortcut(QKeySequence("Ctrl+Shift+A"), this);
    connect(starstruckShortcut, &QShortcut::activated, this, []() {
        SpectrumWidget::toggleStarstruckMode();
    });

    // Minimal-mode auto-enter and Aetherial Strip restore moved down to
    // run AFTER the saved geometry restore at the bottom of the
    // constructor — calling toggleMinimalMode(true) at this point in
    // startup made it snapshot the default initial geometry into
    // FullModeGeometry (corrupting the previous session's saved rect)
    // and restoreGeometry(MinimalModeGeometry) against a window that
    // hadn't been placed on the correct screen yet.  See the geometry
    // restore block lower in the constructor. (#2483)

    // Discovery + heartbeat + SmartLink wiring → wireDiscovery()
    // (MainWindow_Session.cpp, #3351 Phase 2c).
    wireDiscovery();

    // Spot subsystem wiring (DX cluster / spot clients worker thread /
    // HF propagation / dedup+batch forwarding) → wireSpotSubsystem()
    // (MainWindow_Spots.cpp, #3351 Phase 2b). Hoisted back to the
    // constructor so wiring order stays readable here and the spot
    // subsystem doesn't ride along when RadioSession is extracted.
    wireSpotSubsystem();

    // Net Reminder Scheduler: load the operator's saved nets, start the
    // recompute-and-rearm reminder timer, and create the tray/banner notifiers
    // → initNetScheduler() (MainWindow_Nets.cpp). Operator-scoped, client-side;
    // works without a radio connected.
    initNetScheduler();

    // QRZ callsign lookup: CW spotter → lookup service → contact card →
    // wireCallsignLookup() (MainWindow_Callsign.cpp). Client-side; works
    // without a radio connected.
    wireCallsignLookup();

    // Radio-model + TX-audio-stream wiring → wireRadioModel()
    // (MainWindow_Session.cpp, #3351 Phase 2c).
    wireRadioModel();

    // Pan-stream → spectrum, S-history markers, and multi-pan lifecycle →
    // wirePanLifecycle() (MainWindow_Session.cpp, #3351 Phase 2c).
    wirePanLifecycle();

    // ── Per-panadapter signal wiring (extracted for multi-pan support) ──────
    wirePanadapter(m_panApplet);

    // Display overlay connections are now per-pan in wirePanadapter().

    // ── Panadapter stream → audio engine ──────────────────────────────────
    // All VITA-49 traffic arrives on the single client udpport socket owned by
    // PanadapterStream, which strips IF-Data headers and emits pcmFrameReady().
    // The QAudioSink feed is wired in one helper so a Flex-backend swap can
    // rebind it (the stream is destroyed/rebuilt on a family change;
    // pcmFrameReady carries Flex RX audio itself, so a missed rebind is
    // silence rather than a degraded feature).
    wirePanStreamRxAudioSinks();
    // The taps that listen alongside the speaker — QSO recorder RX, CW and RTTY
    // — ride RadioModel's normalized bus instead, so they are wired ONCE here
    // and are never part of the rebind. RadioModel outlives the swap.
    wireRxDemodAudioSinks();
    // Wire the backend-owned seam signals (RX audio + spectrum, used by the sim
    // backend; Flex never emits them). Re-run on backendRebuilt(), the same
    // signal that rebinds the PanadapterStream sinks: a backend swap (RFC #4288)
    // needs both rewirings, so they share one signal.
    wireBackendSeam(m_radioModel.backend());
    connect(&m_radioModel, &RadioModel::backendRebuilt, this,
            [this] {
        // A family switch can destroy an HL2 backend while its uncancellable
        // DSP build is still running. That backend then cannot emit
        // dspSetupFinished(), so cancel its delayed dialog before wiring the
        // replacement backend. Otherwise the overdue timer can mistake the
        // replacement connection animation for the original HL2 connect and
        // show a stale application-modal dialog over Flex/Icom.
        dismissWdspSetupDialog();
        wireBackendSeam(m_radioModel.backend());
    });
    connect(m_audio, &AudioEngine::receivePresentationOutputAudioReady,
            this, [this](const QString& source, const QString& sourceId,
                         const QByteArray& pcm, int sampleRate) {
        const ReceivePresentationSource syncSource =
            source == QLatin1String("kiwi") ? ReceivePresentationSource::KiwiSdr
                                            : ReceivePresentationSource::Flex;
        feedReceivePresentationSyncAudio(syncSource, pcm, sourceId, sampleRate);
    });

    // QSO recorder (#1297): RX float32 from RadioModel's RX-audio bus (every
    // family), TX int16 from txFinalMonitorPcmReady (#3556); MOX-gated into one
    // interleaved stream. TX is also gated on the TX-slot owner, since mic
    // capture keeps running through a CW over (#4281).
    connect(m_audio, &AudioEngine::txFinalMonitorPcmReady,
            m_qsoRecorder, [this](const QByteArray& pcm, TxAudioSource /*source*/) {
        // Evaluated at queued-delivery time on the recorder's thread, so blocks
        // already in flight when ownership flips are gated by the NEW owner —
        // bounded (tens of ms) leakage in both directions at over boundaries.
        if (!micTapOwnsRecorder(m_audio->txRecorderSource())) {
            return;
        }
        m_qsoRecorder->feedTxAudio(pcm);
    });
    // Host-modulated backends (HL2) take their transmit audio from the SAME tap
    // the recorder uses: fully processed, after the test tone, compressor and
    // EQ. One path means the TONE button, the microphone and the recording all
    // agree with what actually goes on the air. A Flex radio modulates on the
    // radio side and ignores this.
    //
    // Transport rides txTransportPcmReady rather than the recorder tap: same
    // samples, but carrying immutable producer provenance across this queued
    // hop. Recorder/monitor consumers stay on the unguarded tap.
    connect(m_audio, &AudioEngine::txTransportPcmReady,
            this, [this](const QByteArray& pcm, TxAudioSource source,
                         const TxCoordinator::Context& context) {
        // Build 374: an ANAN backend with its audio thread takes this signal
        // itself, off this thread (wireBackendSeam) -- not twice.
        if (m_directTxFeed.load(std::memory_order_acquire)) return;
        m_radioModel.submitTxAudio(pcm, AudioEngine::DEFAULT_SAMPLE_RATE,
                                   source, context);
    });
    // ANAN-100D port (06.11): the radio codec's microphone (CDC) is the TX
    // voice chain's input when selected -- one chain for both microphones.
    // From the radio's I/O thread straight to AudioEngine's.
    connect(&m_radioModel, &RadioModel::codecMicPcm, m_audio, &AudioEngine::feedExternalMic,
            Qt::QueuedConnection);
    connect(&m_radioModel, &RadioModel::codecMicInputChanged, m_audio, &AudioEngine::setExternalMicInput,
            Qt::QueuedConnection);
    wireModemAudioCompletion();
    wireTxAudioAuthority();
    connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged,
            m_qsoRecorder, &QsoRecorder::onMoxChanged);
    // CW/CWX path (#2539): break-in keys the radio without a local MOX edge and
    // without a mic-driven txFinalMonitorPcmReady, so voice wiring alone records
    // silence during CW. The record pump feeds our local sidetone, and
    // cwRecordingActiveChanged opens the recorder's TX gate for our CW — driven
    // by our own keyer, so another client's TX never gates our recorder.
    connect(m_audio, &AudioEngine::cwSidetoneRecordPcmReady,
            m_qsoRecorder, &QsoRecorder::feedCwAudio);
    connect(m_audio, &AudioEngine::cwRecordingActiveChanged,
            m_qsoRecorder, &QsoRecorder::setCwOverActive);
    // Queued, unlike the two direct connections below: setCwOverActive reaches
    // applyOverBookkeeping, which touches a QTimer and can open a file, so it
    // must run on the recorder's own thread rather than the AudioEngine's.
    // Mirror the keyer speed so the pump can size the CW over-hang in dit units
    // rather than a fixed wall-clock value (#4281).
    m_audio->setCwWpm(m_radioModel.transmitModel().cwSpeed());
    connect(&m_radioModel.transmitModel(), &TransmitModel::cwSpeedChanged,
            m_audio, [ae = m_audio](int wpm) { ae->setCwWpm(wpm); });
    // Tune carriers raise the interlock as an owned TX but are not a CW over:
    // mirror tune state so cwOverTxActive can exclude them (#4281).
    // TransmitModel sets its flag optimistically before the tune command is
    // even sent, so this mirror cannot lose a race against the interlock rise.
    m_audio->setTuneActive(m_radioModel.transmitModel().isTuning());
    connect(&m_radioModel.transmitModel(), &TransmitModel::tuneChanged,
            m_audio, [ae = m_audio](bool tuning) { ae->setTuneActive(tuning); });
    // Let the CW record pump skip rendering while no file is open (#4281).
    // Direct connections: the slot is a single atomic store that touches no Qt
    // state, and recordingStarted is emitted once the file is open and
    // m_recording is set — so the flag is true before the recorder can accept
    // anything, and a queued hop cannot lose the first elements of an over.
    connect(m_qsoRecorder, &QsoRecorder::recordingStarted,
            m_audio, [ae = m_audio](const QString&) {
        ae->setQsoRecordingActive(true);
    }, Qt::DirectConnection);
    connect(m_qsoRecorder, &QsoRecorder::recordingStopped,
            m_audio, [ae = m_audio](const QString&, int) {
        ae->setQsoRecordingActive(false);
    }, Qt::DirectConnection);

    // ── CW decoder: feed audio ──────────────────────────────────────────
    // Audio feed is global (same audio for all pans) and lives in
    // wireRxDemodAudioSinks() above (RX feed gated on
    // CwDecodeSettings::rxEnabled(), #2417). Text/stats output is routed to the
    // pan owning the active slice via routeCwDecoderOutput(), which re-wires on
    // active slice change (#864).

    // TX-side CW decoder feed (#2417): AudioEngine taps the sidetone
    // generator's mono signal, downsamples 48→24 kHz, and emits the
    // same stereo float32 shape CwDecoder::feedAudio() already accepts.
    // Routed to the dedicated TX decoder so RX and TX decoded text are
    // distinguishable in the panel.  The tap self-gates on
    // AudioEngine::m_cwDecodeTxTapEnabled, which we flip from the
    // moxChanged handler below.
    connect(m_audio, &AudioEngine::txDecodeAudioReady,
            &m_cwDecoderTx, &CwDecoder::feedAudio);

    // Flip the TX-decode tap (and start the decoder if needed) on every
    // MOX edge.  Cheap; refreshCwDecodeState() does all the gating.
    connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged,
            this, [this](bool) { refreshCwDecodeState(); });

    // Push P/CW applet's Pitch + Speed into the TX decoder live (#2417).
    // phoneStateChanged is the bulk-update signal that covers cw_pitch /
    // cw_speed status echoes; refreshCwDecodeState() forwards only when
    // TX-decode is on, so calling it on every phoneStateChanged is cheap.
    connect(&m_radioModel.transmitModel(), &TransmitModel::phoneStateChanged,
            this, [this]() { refreshCwDecodeState(); });

    // RTTY decoder audio feed is wired in wireRxDemodAudioSinks() above,
    // gated on the decoder being running.

    // ── AF gain from applet panel → radio per-slice audio_level ─────────
    connect(m_appletPanel->rxApplet(), &RxApplet::afGainChanged, this, [this](int v) {
        AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
        // ANAN fork build 497 (a user, 18.11: "the volume seems to be taken
        // from the main receiver and overwritten"): the applet's AF slider
        // set the ACTIVE slice's volume, and with a sub receiver shown in the
        // applet the active slice was its receiver -- the slider changed the
        // main receiver's volume and then jumped back to the sub receiver's.
        // The balance next to it always went to the slice shown. Now the
        // volume does too.
        SliceModel* s = m_appletPanel && m_appletPanel->rxApplet()
            ? m_appletPanel->rxApplet()->shownSlice() : nullptr;
        if (!s)
            s = activeSlice();
        if (s) s->setAudioGain(v);
    });

    connect(m_appletPanel->rxApplet(), &RxApplet::directEntryCommitted,
            this, [this](double mhz, const QString& source) {
        if (auto* s = activeSlice()) {
            const QByteArray sourceUtf8 = source.toUtf8();
            applyTuneRequest(s, mhz, TuneIntent::CommandedTargetCenter,
                             sourceUtf8.constData());
        }
    });

    // ── Slice tab toggle: click A/B/C/D → switch active slice (#1278) ──
    // ANAN fork build 515: "+RX" of the receiver row -- the next receiver.
    connect(m_appletPanel->rxApplet(), &RxApplet::addReceiverRequested, this, [this] {
        const SliceModel* base = m_radioModel.slice(0);
        addReceiverFromPan(base ? base->panId() : QString());
    });
    connect(m_appletPanel->rxApplet(), &RxApplet::sliceActivationRequested,
            this, &MainWindow::setActiveSlice);
    // ANAN fork build 565: the receiver row's noise reduction button.
    connect(m_appletPanel->rxApplet(), &RxApplet::rxNrToggled, this, [this](bool on) {
        if (m_activeSliceId < 0)
            return;
        const int owner = AetherSDR::anan_rxdsp::ownerOf(m_activeSliceId);
        if (const SliceModel* sl = m_radioModel.slice(owner))
            AetherSDR::anan_rxdsp::noteMode(owner, sl->mode());   // build 1183
        AetherSDR::anan_rxdsp::setNr(owner, on, AetherSDR::anan_rxdsp::nrMethod(owner));
        if (on)
            ananReceiverNrChosen();   // build 1119
        ananRxNrApply();
        m_appletPanel->rxApplet()->refreshRxDspButtons();
    });
    // Build 610: the same from MIDI / shortcuts / CAT / TCI (RadioModel).
    connect(&m_radioModel, &RadioModel::ananReceiverNrRequested, this,
            [this](int sliceId, bool on) { ananSetReceiverNr(sliceId, on); });
    connect(m_appletPanel->rxApplet(), &RxApplet::rxNrMethodChosen, this, [this](const QString& method) {
        if (m_activeSliceId < 0)
            return;
        const int owner = AetherSDR::anan_rxdsp::ownerOf(m_activeSliceId);
        if (const SliceModel* sl = m_radioModel.slice(owner))
            AetherSDR::anan_rxdsp::noteMode(owner, sl->mode());   // build 1183
        // Build 1204: in CW the CW method (NR2 / NNR CW models), kept apart.
        if (AetherSDR::anan_rxdsp::ownerInCw(owner))
            AetherSDR::anan_rxdsp::setNrMethodCw(owner, method);
        AetherSDR::anan_rxdsp::setNr(owner, AetherSDR::anan_rxdsp::nrOn(owner), method);
        if (AetherSDR::anan_rxdsp::nrOn(owner))
            ananReceiverNrChosen();   // build 1119
        ananRxNrApply();
        m_appletPanel->rxApplet()->refreshRxDspButtons();
    });
    {
        auto* nrSync = new QTimer(this);
        nrSync->setInterval(500);
        connect(nrSync, &QTimer::timeout, this, &MainWindow::ananRxNrSyncFromEngine);
        nrSync->start();
    }
    // ANAN fork build 590 (operator, 21.11: "the NR GAIN box at the bottom of
    // the NR2 window has no signal, connect it"): the NR2 gain measured in
    // the selected receiver (WDSP patch 29) is the strip's reading.
    connect(&m_radioModel, &RadioModel::ananNr2Gain, this, [this](int sliceId, float gain) {
        if (!m_audio || m_activeSliceId < 0
            || AetherSDR::anan_rxdsp::ownerOf(m_activeSliceId) != sliceId)
            return;
        QMetaObject::invokeMethod(m_audio, [audio = m_audio, gain]() {
            audio->setExternalNr2Gain(gain);
        });
    });
    connect(m_appletPanel->rxApplet(), &RxApplet::calibrateAgcTRequested,
            this, &MainWindow::showAgcCalibrationDialog);
    // Sync slice tab capacity after radio info/status reports actual capacity.
    // This edge runs at the START of a connect, which is what lets a Flex draw
    // its tabs before the first slice arrives (#2243).
    connect(&m_radioModel, &RadioModel::infoChanged, this, [this]() {
        if (m_radioModel.model().isEmpty()) {
            return;
        }

        m_appletPanel->setMaxSlices(ReceiverSlotCount::forCeiling(
            m_radioModel.maxSlices(), m_radioModel.slices()));
        m_appletPanel->updateSliceButtons(m_radioModel.slices(), m_activeSliceId);
    });
    // ...and on every later edge that can move the count, including a backend's
    // post-connect capabilitiesChanged (#5775, #5776). The CAT letters are
    // refreshed with it; on disconnect (count 0) onConnectionStateChanged resets
    // them through applyCatPortCount().
    auto* receiverSlots = new ReceiverSlotCount(&m_radioModel, this);
    connect(receiverSlots, &ReceiverSlotCount::countChanged, this, [this](int count) {
        if (count <= 0) {
            return;
        }
        m_appletPanel->setMaxSlices(count);
        m_appletPanel->updateSliceButtons(m_radioModel.slices(), m_activeSliceId);
        applyCatPortCount();
    });

    // Radio info can arrive after onConnectionStateChanged, so refresh the labels.
    connect(&m_radioModel, &RadioModel::infoChanged, this, [this]() {
        if (m_radioInfoLabel && !m_radioModel.model().isEmpty())
            m_radioInfoLabel->setText(m_radioModel.model());
        if (m_radioVersionLabel && !m_radioModel.version().isEmpty())
            m_radioVersionLabel->setText(statusBarVersionText(
                m_radioModel.versionLabel(), m_radioModel.version()));
        refreshRadioIdentityLabels();
        // Radio-authoritative identity includes an explicitly cleared nickname.
        if (m_stationLabel) {
            if (setStatusBarStationText(m_stationLabel, m_radioModel.nickname())) {
                updateStatusBarMinimumWidth();
            }
        }
    });

    // Propagate late-arriving SmartSDR+ subscription + dual-SCU diversity
    // eligibility to all existing VFOs. Both depend on radio info (license
    // subscription / model) that can arrive after a slice is created — in
    // which case onSliceAdded reads empty strings and the VFO gets stuck in
    // the wrong state (#1356 for SmartSDR+, #1503 for DIV).
    connect(&m_radioModel, &RadioModel::infoChanged, this, [this]() {
        const bool hasPlus = m_radioModel.licenseSubscription().contains("SmartSDR+");
        const bool divAllowed = m_radioModel.isDiversityAllowed();
        // Refresh extended-DSP (NRL/NRS/RNN/NRF) visibility here too: onSliceAdded
        // pushes it once at slice creation, but if the `model` status arrives after
        // the slice (e.g. GUIClientID session restore) that one-shot value is stale
        // — the AU-510 symptom where the extended filters never appeared. (#2177)
        const bool hasExtendedDsp = m_radioModel.hasExtendedDspFilters();
        if (m_panStack) {
            for (auto* applet : m_panStack->allApplets()) {
                auto* sw = applet->spectrumWidget();
                for (auto* vfo : sw->findChildren<VfoWidget*>()) {
                    vfo->setSmartSdrPlus(hasPlus);
                    vfo->setDiversityAllowed(divAllowed);
                    vfo->setHasExtendedDsp(hasExtendedDsp);
                }
            }
        }
    });

    // "license feature" statuses answer "sub license all" asynchronously, well
    // after the DVK indicator is first painted, and the set is cleared on
    // disconnect — so the DVK entitlement gate has to be re-evaluated on every
    // change rather than sampled once. (The clear-on-disconnect emit is what
    // returns the indicator to its unknown-entitlement, fail-open state before
    // the next radio's statuses arrive.)
    connect(&m_radioModel, &RadioModel::licenseFeaturesChanged, this,
            &MainWindow::updateKeyerAvailability);

    // Client-side DSP buttons (NR2 / NR4 / MNR / BNR / DFNR / RN2) now
    // live only in the AetherDSP applet, which owns its own
    // *EnabledChanged subscriptions.

    connect(m_appletPanel->rxApplet(), &RxApplet::muteAllToggled,
            this, &MainWindow::onMuteAllSlicesToggle);

    // ANAN fork build 1189: FTX picked in the receiver applet's mode list.
    connect(m_appletPanel->rxApplet(), &RxApplet::ftxActivated, this,
            [this](int sliceId) { activateFtx(sliceId); }, Qt::QueuedConnection);
    // Build 1190: another mode picked in that list while FTX has the receiver
    // ends FTX (frequency, filter and pan width as before it), then sets it.
    connect(m_appletPanel->rxApplet(), &RxApplet::ftxExitToMode, this,
            [this](int sliceId, const QString& mode) {
        if (m_ftxSliceId != sliceId)
            return;
        deactivateFtx(true);
#ifdef HAVE_RADE
        if (mode == QLatin1String("FDV")) {
            activateRADE(sliceId);
            return;
        }
#endif
        if (SliceModel* s = m_radioModel.slice(sliceId); s && s->mode() != mode)
            s->setMode(mode);
        if (m_appletPanel && m_appletPanel->rxApplet())
            m_appletPanel->rxApplet()->refreshModeDisplay();
    }, Qt::QueuedConnection);

#ifdef HAVE_RADE
    connect(m_appletPanel->rxApplet(), &RxApplet::radeActivated,
            this, [this](bool on, int sliceId) {
        if (on) activateRADE(sliceId);
        else if (sliceId == m_radeSliceId) deactivateRADE();
    });
#endif

    connect(m_appletPanel->rxApplet(), &RxApplet::wfmActivated,
            this, [this](bool on, int sliceId) {
        if (on) activateWFM(sliceId);
        // Only the WFM slice may deactivate (a mode change on another slice
        // must not kill a running demod), and not during the activation
        // cooldown, which debounces the slice-sync churn that emits spurious
        // off events right after activation.
        else if (sliceId == m_wfmSliceId && !m_wfmCooldown) deactivateWFM();
    });

    // ── Tuning step size ───────────────────────────────────────────────────
    // Two connections, split by source.  stepSizeChanged fires for ANY step
    // change, including radio-driven syncs (syncStepFromSlice) after a memory
    // recall or band crossing — so only source-agnostic bookkeeping that must
    // track the radio's current step belongs here.  Per-pan
    // SpectrumWidget::setStepSize connections are made in wirePanadapter() so
    // all pans (including new ones added at runtime) stay in sync.
    connect(m_appletPanel->rxApplet(), &RxApplet::stepSizeChanged,
            this, [this](int step) {
        if (m_flexControlDialog)
            m_flexControlDialog->setStepSize(step);
        // Invalidate persistent encoder accumulators so the next tick rebases
        // and re-snaps to the new step grid. Without this, an in-flight target
        // computed against the previous step size carries an off-grid residual
        // (e.g. step 20 Hz → 500 Hz leaves a 60 Hz tail; #3260).  This must run
        // for radio-driven step changes too, so it stays on stepSizeChanged.
        m_flexTargetMhz = -1.0;
        m_flexCoalesceTimer.stop();
#ifdef HAVE_MIDI
        m_midiTuneTargetMhz = -1.0;
        m_midiTuneIdleTimer.stop();
        m_midiTuneTargetMhzB = -1.0;
        m_midiTuneIdleTimerB.stop();
#endif
    });
    // Deliberate operator step changes only (STEP buttons/scroll, cycle
    // shortcuts, encoder push).  These push to the radio, persist, and show a
    // brief toast.  Routing them through stepSizeChangedByUser keeps them off
    // radio-driven syncs — otherwise every memory-spot recall or band crossing
    // echoes a redundant `slice set step=` and spams a "Step: …" toast
    // (the radio is already authoritative for the slice's step).
    connect(m_appletPanel->rxApplet(), &RxApplet::stepSizeChangedByUser,
            this, &MainWindow::applyOperatorTuningStep);
    int savedStep = AppSettings::instance().value("TuningStepSize", "100").toInt();
    for (auto* a : m_panStack->allApplets()) a->spectrumWidget()->setStepSize(savedStep);
    m_appletPanel->rxApplet()->setInitialStepSize(savedStep);

    // ── Antenna list from radio → applet panel ─────────────────────────────
    connect(&m_radioModel, &RadioModel::antListChanged,
            m_appletPanel, &AppletPanel::setAntennaList);
    // Overlay-menu antenna wiring is now per-pan in wirePanadapter() (#1260).
    // Antenna list and S-meter are now wired per-widget in onSliceAdded.

    // ── Title bar: PC Audio, master volume, headphone volume ────────────────
    // The remote_audio_rx stream controls the radio's audio routing:
    // stream exists → audio to PC; stream removed → audio to radio speakers.
    // TCI clients get RX audio via DAX (#1331), not this stream, so PC Audio
    // is free to toggle the stream purely on its own local-sink needs.
    connect(m_titleBar, &TitleBar::pcAudioToggled, this, [this](bool on) {
        if (on) {
            // Restart the local audio sink to recover from stale WASAPI sessions
            // (e.g. after Teams/Zoom reconfigures the audio endpoint). (#1569)
            QMetaObject::invokeMethod(m_audio, [this]() {
                m_audio->stopRxStream();
                m_audio->startRxStream();
            });
            m_radioModel.createRxAudioStream();
        } else {
            // Stop the local sink so audio isn't played locally, then drop
            // the remote_audio_rx stream. TCI clients get RX audio via DAX
            // (#1331), not this stream, so there's no client to keep it
            // alive for.
            QMetaObject::invokeMethod(m_audio, [this]() {
                m_audio->stopRxStream();
            });
            m_radioModel.removeRxAudioStream();
        }

        // Re-apply master volume: applyMasterVolume() targets the local sink
        // with PC Audio on and the radio output with it off, so the new
        // destination needs the level. Only where the client keeps the radio's
        // level: on a Flex this would overwrite the radio's own `mixer lineout gain`.
        if (m_radioModel.backendCapabilities().clientSettingsDomains.testFlag(
                RadioCapabilities::ClientSettingsDomain::ReceiveOutputLevel)) {
            const int level = m_radioModel.activeOutputVolumePercent();
            // The slider shows the newly active level; setMasterVolume() is
            // signal-blocked, so this does not apply it twice.
            if (m_titleBar)
                m_titleBar->setMasterVolume(level);
            applyMasterVolume(level);
        }

        // On Icom this CLICK -- and only a click -- asks the radio to switch
        // DATA OFF MOD: the network source while on, and whatever the operator
        // had before we first touched it while off. DATA MOD is deliberately
        // left alone, since digital-mode routing is independent operator state.
        //
        // Guarded on the connection for the same reason the audio calls below
        // are: with no session the write is dropped anyway, and all a
        // disconnected click could still do is raise the unverified-model
        // advisory about a radio that is not there.
        const RadioCapabilities caps = m_radioModel.backendCapabilities();
        if (m_radioModel.isConnected()) {
            m_radioModel.setPcAudioEnabled(on);
        }
        if (m_radioModel.isConnected() && caps.takesTxAudioOverSeam
            && !caps.hostModulates) {
            if (on && !m_audio->isTxStreaming()) {
                audioStartTx(m_radioModel.radioAddress(), 4991);
            } else if (!on && m_audio->isTxStreaming()) {
                audioStopTx();
            }
        }
        syncTitleBarOutput();
    });
    // Master volume — title bar slider routes through applyMasterVolume()
    // so the TCI `volume:N;` command (#1764) can hit the same code path
    // when tciServer() is created later in this constructor.
    connect(m_titleBar, &TitleBar::masterVolumeChanged,
            this, &MainWindow::applyMasterVolume);
    connect(m_titleBar, &TitleBar::headphoneVolumeChanged,
            &m_radioModel, &RadioModel::setHeadphoneGain);
    // ANAN-100D port: the radio codec's own volume / mute from the title bar.
    connect(m_titleBar, &TitleBar::codecVolumeChanged, this, [this](int pct) {
        const bool muted = AppSettings::instance().value("CodecMuted", "False").toString() == "True";
        m_radioModel.setCodecVolume(muted ? 0 : pct);
    });
    connect(m_titleBar, &TitleBar::codecMuteChanged, this, [this](bool muted) {
        m_radioModel.setCodecVolume(
            muted ? 0 : std::clamp(AppSettings::instance().value("CodecVolume", 1).toInt(), 0, 100));
    });
    connect(m_titleBar, &TitleBar::lineoutMuteChanged, this, [this](bool muted) {
        // Both paths where the radio has a line out (#4665); a radio without
        // one has only this computer's output to mute (MixerControlAvailability.h).
        const bool lineout = lineoutControlsAvailable(
            m_radioModel.isConnected(), m_radioModel.hasCommandPlane(),
            m_radioModel.backendCapabilities().lineoutControl.has_value());
        const bool pcAudio = AppSettings::instance()
            .value("PcAudioEnabled", "True").toString() == "True";
        if (!lineout && !pcAudio) {
            // Neither output is ours to mute: refuse as the master knob does,
            // and put the icon back.
            showUnsupportedControlNotice();
            syncTitleBarOutput();
            return;
        }
        if (lineout) {
            m_radioModel.setLineoutMute(muted);
        }
        m_audio->setMuted(muted);
    });
    connect(m_audio, &AudioEngine::mutedChanged, this, [this](bool muted) {
        syncTitleBarOutput();
        auto& s = AppSettings::instance();
        s.setValue("PcAudioMuted", muted ? "True" : "False");
        s.save();
    });

    // PooDoo RX chain status tiles → wirePooDooTiles()
    // (MainWindow_DspApplets.cpp, #3351 Phase 2d).
    wirePooDooTiles();

    connect(m_titleBar, &TitleBar::headphoneMuteChanged,
            &m_radioModel, &RadioModel::setHeadphoneMute);
    connect(&m_radioModel, &RadioModel::audioOutputChanged, this, [this]() {
        m_titleBar->setHeadphoneVolume(m_radioModel.headphoneGain());
        m_titleBar->setHeadphoneMuted(m_radioModel.headphoneMute());
        syncTitleBarOutput();
    });

    // Multi-Flex: show when another client is transmitting
    connect(&m_radioModel, &RadioModel::txOwnerChanged,
            m_titleBar, &TitleBar::setOtherClientTx);

    // Status-bar transmit timer — runs only for operator MOX/PTT/VOX, never
    // TCI/DAX (the model gates the source). Hidden idle; 15s hold + fade on
    // unkey is handled inside TitleBar.
    connect(&m_radioModel, &RadioModel::operatorTransmitChanged,
            m_titleBar, &TitleBar::setOperatorTransmitting);

    // Multi-Flex: title bar indicator when other clients are connected
    connect(&m_radioModel, &RadioModel::otherClientsChanged,
            m_titleBar, &TitleBar::setMultiFlexStatus);
    connect(&m_radioModel, &RadioModel::clientConnected,
            this, [this](quint32 handle,
                         const QString& source,
                         const QString& station,
                         const QString& program) {
        statusBar()->showMessage(
            clientConnectionStatusMessage(handle, source, station, program),
            3000);
    });

    // Apply saved master volume
    int savedMasterVol = AppSettings::instance().value("MasterVolume", "1").toInt();
    m_audio->setRxVolume(savedMasterVol / 100.0f);

    // Restore saved mute state (#1571)
    bool savedMute = AppSettings::instance().value("PcAudioMuted", "False").toString() == "True";
    if (savedMute) {
        m_audio->setMuted(true);
    }
    syncTitleBarOutput();


    // Meter wiring (S-Meter / Tuner / MTR / HLTH / TX applets) →
    // wireMeters() (MainWindow_Wiring.cpp, #3351 Phase 2a).
    wireMeters();
    // External-controller wiring → wireExternalControllers()
    // (MainWindow_Controllers.cpp, #3351 Phase 2a).
    wireExternalControllers();

    // Client-DSP applet wiring (P/CW, PHNE, EQ, client DSP family, TX chain,
    // PUDU monitor, RX chain edit) → wireDspApplets()
    // (MainWindow_DspApplets.cpp, #3351 Phase 2d).
    wireDspApplets();
    wireWorkspaceCanvas();   // RFC #4887 phase 3 — MainWindow_Workspace.cpp

    // PROC / NOR / DX / DX+ -> the client compressor, on a radio that modulates
    // on this host. After wireDspApplets(), which is what gives the applet panel
    // the AudioEngine this reaches back through.
    wireHostModulatedVoiceChain();


    // ── Antenna Genius / ShackSwitch applets ────────────────────────────────
    // Both share AntennaGeniusModel (ShackSwitch speaks the AG protocol).
    // On device discovery we check the name: "ShackSwitch" → ShackSwitch applet,
    // anything else → Antenna Genius applet. On device lost, hide both.
    m_appletPanel->agApplet()->setModel(&m_antennaGenius);
    m_appletPanel->ssApplet()->setModel(&m_antennaGenius);

    connect(&m_antennaGenius, &AntennaGeniusModel::deviceDiscovered,
            this, [this](const AgDeviceInfo& info) {
        const bool isSS = AntennaGeniusModel::isShackSwitch(info);
        m_appletPanel->setShackSwitchVisible(isSS);
        m_appletPanel->setAgVisible(!isSS);
        if (isSS) {
            // Clear saved AG IP so ShackSwitch never auto-connects via the AG path again
            AppSettings::instance().setValue("AG_ManualIp", QString());
        }
    });

    // On TCP connect: re-check device type (manual-IP path serial is now enriched
    // from discovered list; if still manual, fall back to IP lookup).
    // Also clears AG_ManualIp if we're connected to a ShackSwitch so it won't
    // auto-connect via the AG path on the next startup.
    connect(&m_antennaGenius, &AntennaGeniusModel::connected,
            this, [this]() {
        const AgDeviceInfo& dev = m_antennaGenius.connectedDevice();
        bool isSS = AntennaGeniusModel::isShackSwitch(dev);
        if (!isSS) {
            // UDP may not have arrived yet — look up by IP in discovered list
            for (const auto& d : m_antennaGenius.discoveredDevices()) {
                if (!d.ip.isNull() && d.ip == dev.ip) {
                    isSS = AntennaGeniusModel::isShackSwitch(d);
                    break;
                }
            }
        }
        if (isSS) {
            m_appletPanel->setShackSwitchVisible(true);
            m_appletPanel->setAgVisible(false);
            // Stop the AG row auto-connecting to ShackSwitch on next startup
            AppSettings::instance().setValue("AG_ManualIp", QString());
        }
    });

    connect(&m_antennaGenius, &AntennaGeniusModel::presenceChanged,
            this, [this](bool present) {
        if (!present) {
            m_appletPanel->setAgVisible(false);
            m_appletPanel->setShackSwitchVisible(false);
        }
    });

    // On disconnect, if the device that was connected was a ShackSwitch and
    // there is no longer a saved SS_ManualIp (e.g. the user cleared it via
    // the Peripherals tab), hide the SS button. A UDP-discovered SS will
    // re-show the button via deviceDiscovered if the hardware is still
    // broadcasting. The model never emits presenceChanged(false) on simple
    // disconnect, so this handler is needed to bridge the gap.
    connect(&m_antennaGenius, &AntennaGeniusModel::disconnected,
            this, [this]() {
        const AgDeviceInfo& dev = m_antennaGenius.connectedDevice();
        const bool wasSS = AntennaGeniusModel::isShackSwitch(dev);
        if (!wasSS) return;
        const QString ssIp =
            AppSettings::instance().value("SS_ManualIp", "").toString();
        if (ssIp.isEmpty()) {
            m_appletPanel->setShackSwitchVisible(false);
        }
    });

    // Unified CAT ports → wireCatPorts() (MainWindow_Session.cpp, #3351 Phase 2d).
    wireCatPorts();

    // DAX IQ routing wiring — established once at construction for all platforms
    // (independent of the audio bridge) → wireDaxIq() (MainWindow_Session.cpp;
    // extracted #3351 Phase 2d, de-gated #3522).
    wireDaxIq();

    // ── Status bar telemetry ──────────────────────────────────────────────────
    // Quality-level colors come from networkQualityColor() (MainWindowHelpers)
    // so the footer label and the diagnostics tooltip share one mapping and
    // never diverge (e.g. "Off" is neutral grey in both, not green here).
    // Map an fps cap to the matching quality-level color for the throttle indicator.
    auto fpsCapColor = [](int fpsCap) -> QString {
        if (fpsCap <= 4) return QStringLiteral("#cc3333"); // Poor
        if (fpsCap <= 8) return QStringLiteral("#cc9900"); // Fair
        return QStringLiteral("#00b4d8");                  // Good
    };

    connect(&m_radioModel, &RadioModel::networkQualityChanged,
            this, [this](const QString& quality, int pingMs) {
        const QString color = networkQualityColor(quality);
        // Append fps cap so users understand why moving the fps slider has no effect.
        // Show "(restoring)" during the min-dwell hold so testers can distinguish
        // stuck throttle from a deliberate stability wait.
        const bool dwellPending = m_adaptiveFpsCap > 0 && m_radioModel.pendingThrottleLift();
        const QString capSuffix = m_adaptiveFpsCap > 0
            ? (dwellPending
               ? QStringLiteral(" · %1 fps cap (restoring)").arg(m_adaptiveFpsCap)
               : QStringLiteral(" · %1 fps cap").arg(m_adaptiveFpsCap))
            : QString();
        m_networkLabel->setText(QString("[<span style='color:%1'>%2</span>]")
            .arg(color, quality + capSuffix));
        Q_UNUSED(pingMs);
        const QString tooltip = buildNetworkTooltip(m_radioModel,
                                                     m_adaptiveFpsCap,
                                                     dwellPending);
        m_networkLabel->setToolTip(tooltip);
        m_networkStatusBlock->setToolTip(tooltip);
    });

    connect(&m_radioModel, &RadioModel::adaptiveThrottleChanged,
            this, [this, fpsCapColor](bool active, int fpsCap) {
        m_adaptiveThrottleActive = active;
        m_adaptiveFpsCap = active ? fpsCap : 0;
        if (m_titleBar)
            m_titleBar->setThrottleFlashColor(active ? fpsCapColor(fpsCap) : QString{});
        if (!active) {
            // Throttle lifted — restore the radio values captured in each
            // SpectrumWidget before the transient cap status arrived. Live
            // fps/line-duration status is deliberately held out of the widgets
            // while throttled, so the cap never becomes profile state.
            if (profileLoadRadioStateWritesHeld()) {
                qCDebug(lcProtocol)
                    << "MainWindow: adaptive throttle restore suppressed during profile load";
                return;
            }
            if (!m_panStack) return;
            for (auto* applet : m_panStack->allApplets()) {
                if (!applet) continue;
                auto* sw = applet->spectrumWidget();
                if (!sw) continue;
                const QString panId = applet->panId();
                // Route through requestPanDisplayRates, not raw Flex wire text: a
                // backend that shapes its own display rate (HL2) has no Flex
                // command sink, so the restore silently never arrived and an FPS
                // change made while throttled was lost for good. The dispatcher
                // picks the seam or the wire per backend. (#4470)
                m_radioModel.requestPanDisplayRates(panId, sw->fftFps(),
                                                    sw->wfLineDuration());
            }
        }
    });

    connect(&m_radioModel.meterModel(), &MeterModel::hwTelemetryChanged,
            this, [this](float paTemp, float supplyVolts) {
        m_lastPaTempC = paTemp;
        m_hasPaTempTelemetry = m_radioModel.meterModel().hasPaTemp();
        updatePaTempLabel();
        // A bare dash, no unit, for a rail the radio has not reported (as in
        // the Radio Health dialog); this signal fires for either telemetry half,
        // so a PA-temp-only radio (HL2) must not print a 0.00 V. Independent of
        // hasSupplyVoltageTelemetry, which decides whether the readout is
        // offered, not what it may claim.
        const auto& meters = m_radioModel.meterModel();
        const bool presentPaCurrent =
            m_paCurrentStatusPreferred && meters.hasPaCurrentMeter();
        m_supplyVoltLabel->setText(
            meters.hasSupplyVoltage()
                ? QStringLiteral("%1%2 V")
                      .arg(presentPaCurrent
                               ? QStringLiteral("Vd ") : QString(),
                           QString::number(supplyVolts, 'f', 2))
                : QStringLiteral("—"));

        // Update station label (nickname arrives via status after connect)
        const QString nick = m_radioModel.nickname();
        if (setStatusBarStationText(m_stationLabel, nick)) {
            updateStatusBarMinimumWidth();
        }
    });
    connect(&m_radioModel.meterModel(), &MeterModel::paCurrentChanged,
            this, [this](float) { updatePaTempLabel(); });
    connect(&m_radioModel.transmitModel(), &TransmitModel::transmittingChanged,
            this, [this](bool) { updatePaTempLabel(); });
    connect(&m_radioModel.transmitModel(), &TransmitModel::tuneChanged,
            this, [this](bool) { updatePaTempLabel(); });

    // Raise the TGXL and PGXL poll rates the moment we key, rather than
    // waiting for a ptt/state field to come back in a status frame. The connection can work that
    // out for itself, but only one receive poll later -- 250 ms, which is
    // most of the first syllable and exactly where the peak we are trying to
    // catch lives. TUNE counts as well: it is a carrier through the same
    // tuner. Dropping back is left to the status frames, so the rate stays
    // high long enough to catch the tail of the last syllable.
    {
        const auto raiseTgxlRate = [this](bool on) {
            if (on) {
                m_tgxlConn.setTransmitting(true);
                m_pgxlConn.setTransmitting(true);
            }
        };
        connect(&m_radioModel.transmitModel(), &TransmitModel::transmittingChanged,
                this, raiseTgxlRate);
        connect(&m_radioModel.transmitModel(), &TransmitModel::tuneChanged,
                this, raiseTgxlRate);
    }
    // stateChanged() too, now that the gate above reads isMox(). Backend MOX
    // is assigned with a bare `changed |= assign(d.mox, m_mox)`
    // (TransmitModel.cpp:84) and deliberately does NOT raise moxChanged --
    // routing it through setTransmitting() would open this client's
    // mic/DAX/serial-PTT paths when the radio is keyed by someone else. It
    // folds into the catch-all stateChanged() instead, so that is the only
    // signal a radio-initiated key actually raises. Without this the label
    // would refresh only when a paCurrent sample happened to arrive -- correct
    // by luck rather than by wiring.
    connect(&m_radioModel.transmitModel(), &TransmitModel::stateChanged,
            this, [this]() { updatePaTempLabel(); });

    auto normalizeOscillatorValue = [](QString value) {
        value = value.trimmed().toLower();
        return value == "ext" ? QStringLiteral("external") : value;
    };
    auto oscillatorName = [normalizeOscillatorValue](const QString& value, bool compact) {
        const QString normalized = normalizeOscillatorValue(value);
        if (normalized == "auto") return QStringLiteral("Auto");
        if (normalized == "external")
            return compact ? QStringLiteral("Ext 10M") : QStringLiteral("External 10 MHz");
        if (normalized == "gpsdo") return QStringLiteral("GPSDO");
        if (normalized == "tcxo") return QStringLiteral("TCXO");
        return value.trimmed().isEmpty() ? QStringLiteral("Unknown") : value.toUpper();
    };
    auto updateFrequencyReferenceLabel = [this, normalizeOscillatorValue, oscillatorName] {
        const RadioCapabilities caps = m_radioModel.backendCapabilities();
        const QString state = normalizeOscillatorValue(m_radioModel.oscState());
        const QString setting = normalizeOscillatorValue(m_radioModel.oscSetting());
        const bool locked = m_radioModel.oscLocked();

        QString sourceLabel;
        QString statusLabel;
        if (caps.hasGpsLocation && !caps.hasGpsFrequencyReference) {
            // A position receiver is not a frequency reference. Keep the
            // compact status-bar identity and fix state privacy-safe while
            // the live position details remain available in the GPS dashboard.
            sourceLabel = QStringLiteral("Int. GPS");
            // A hand-entered position (IC-705 GPS Select = Manual) is usable
            // but it is not a fix; say so rather than printing "Locked".
            const QString positionStatus = m_radioModel.gpsPositionValid()
                ? (m_radioModel.gpsSource() == QLatin1String("Manual")
                       ? QStringLiteral("Manual") : QStringLiteral("Locked"))
                : (m_radioModel.gpsStatus().isEmpty()
                       ? QStringLiteral("Waiting") : m_radioModel.gpsStatus());
            statusLabel = QStringLiteral("[%1]").arg(positionStatus);
        } else if (state.isEmpty()) {
            sourceLabel = QStringLiteral("Ref: --");
            statusLabel = QStringLiteral("[Waiting]");
        } else if (state == "gpsdo") {
            if (locked && (m_radioModel.gpsTracked() > 0 || m_radioModel.gpsVisible() > 0)) {
                sourceLabel = QStringLiteral("GPS: %1/%2")
                                  .arg(m_radioModel.gpsTracked())
                                  .arg(m_radioModel.gpsVisible());
            } else {
                sourceLabel = QStringLiteral("Ref: GPSDO");
            }
            statusLabel = locked && !m_radioModel.gpsStatus().isEmpty()
                ? QStringLiteral("[%1]").arg(m_radioModel.gpsStatus())
                : QStringLiteral("[%1]").arg(locked ? "Locked" : "Unlocked");
        } else if (state == "external") {
            sourceLabel = QStringLiteral("Ref: Ext 10M");
            statusLabel = !m_radioModel.extPresent()
                ? QStringLiteral("[No 10M]")
                : QStringLiteral("[%1]").arg(locked ? "Locked" : "Unlocked");
        } else {
            sourceLabel = QStringLiteral("Ref: %1").arg(oscillatorName(state, true));
            statusLabel = QStringLiteral("[%1]").arg(locked ? "Locked" : "Unlocked");
        }

        m_gpsLabel->setText(sourceLabel);
        m_gpsStatusLabel->setText(statusLabel);

        QString tooltip;
        if (caps.hasGpsLocation && !caps.hasGpsFrequencyReference) {
            tooltip = QStringLiteral("GPS position receiver\nSource: %1\nStatus: %2")
                .arg(m_radioModel.gpsSource().isEmpty() ? QStringLiteral("Unknown")
                                                        : m_radioModel.gpsSource(),
                     m_radioModel.gpsStatus().isEmpty() ? QStringLiteral("Waiting")
                                                        : m_radioModel.gpsStatus());
        } else {
            tooltip = QStringLiteral("10 MHz reference\nSetting: %1\nActual: %2\nLock: %3")
                .arg(oscillatorName(setting, false),
                     oscillatorName(state, false),
                     locked ? QStringLiteral("Locked") : QStringLiteral("Unlocked"));
        }
        if (state == "external") {
            tooltip += QStringLiteral("\nExternal 10 MHz: %1")
                .arg(m_radioModel.extPresent() ? QStringLiteral("detected")
                                                : QStringLiteral("not detected"));
        }
        if (state == "gpsdo") {
            tooltip += QStringLiteral("\nGPS: %1/%2 satellites")
                .arg(m_radioModel.gpsTracked())
                .arg(m_radioModel.gpsVisible());
            if (!m_radioModel.gpsStatus().isEmpty())
                tooltip += QStringLiteral("\nGPS status: %1").arg(m_radioModel.gpsStatus());
        }
        m_gpsLabel->setToolTip(tooltip);
        m_gpsStatusLabel->setToolTip(tooltip);
    };

    // Frequency reference label from oscillator status (#478)
    // Show radio oscillator state immediately; GPS status only adds details.
    connect(&m_radioModel, &RadioModel::oscillatorChanged, this,
            [this, updateFrequencyReferenceLabel] {
        updateFrequencyReferenceLabel();
        // Optional GPSDO presence arrives after the connection capability
        // event, so re-evaluate the unit-level GPS gate on live oscillator
        // status rather than leaving the initial hidden state latched.
        applyCapabilitiesToUi(m_radioModel.isConnected(),
                              m_radioModel.backendCapabilities());
    });
    updateFrequencyReferenceLabel();

    connect(&m_radioModel, &RadioModel::gpsStatusChanged,
            this, [this, normalizeOscillatorValue, updateFrequencyReferenceLabel](
                         const QString& /*status*/, int /*tracked*/, int /*visible*/,
                         const QString& /*grid*/, const QString& /*alt*/,
                         const QString& /*lat*/, const QString& /*lon*/,
                         const QString& utcTime) {
        updateFrequencyReferenceLabel();
        // Some firmware establishes presence through the GPS status object
        // rather than an oscillator flag.
        applyCapabilitiesToUi(m_radioModel.isConnected(),
                              m_radioModel.backendCapabilities());

        // A locked frequency reference can persist without a valid GPS fix.
        // Use independently usable GPS time or fall back to the computer clock.
        const RadioCapabilities caps = m_radioModel.backendCapabilities();
        const bool usablePositionTime = caps.hasGpsLocation
            && !caps.hasGpsFrequencyReference
            && m_radioModel.gpsPositionValid();
        if (!utcTime.isEmpty()
            && m_radioModel.gpsTimeValid()
            && (usablePositionTime
                || (normalizeOscillatorValue(m_radioModel.oscState()) == "gpsdo"
                    && m_radioModel.oscLocked()))) {
            m_gpsTimeLabel->setText(utcTime);
            m_useSystemClock = false;
        } else {
            m_useSystemClock = true;
        }
    });

    // System clock fallback when no GPS is installed
    auto* clockTimer = new QTimer(this);
    connect(clockTimer, &QTimer::timeout, this, [this] {
        auto utc = QDateTime::currentDateTimeUtc();
        // Show the (UTC) date in the operator's regional field order rather than
        // a fixed ISO yyyy-MM-dd (#3511). Force a 4-digit year: the locale's
        // short format is often 2-digit (e.g. 6/21/26), which loses precision
        // and is easy to misread.
        const QLocale loc = QLocale::system();
        QString dateFmt = loc.dateFormat(QLocale::ShortFormat);
        if (!dateFmt.contains(QLatin1String("yyyy")))
            dateFmt.replace(QLatin1String("yy"), QLatin1String("yyyy"));
        QDate displayDate = utc.date();
        if (!m_useSystemClock) {
            const QDate radioDate = QDate::fromString(m_radioModel.gpsDate(), Qt::ISODate);
            if (radioDate.isValid()) {
                displayDate = radioDate;
            }
        }
        m_gpsDateLabel->setText(loc.toString(displayDate, dateFmt));
        if (m_useSystemClock) {
            m_gpsTimeLabel->setText(utc.toString("HH:mm:ssZ"));
        }
    });
    clockTimer->start(1000);

    // ANAN fork build 1070 (operator, 15.12: "at start the screen should get
    // the layout of the device used last at once; now the Flex one loads and
    // it confuses people"). The backend -- and with it the capabilities the
    // screen is laid out by -- was the Flex one until a radio connected. The
    // family used last is set up now; a settings store from before this
    // build that has ANAN state in it counts as ANAN.
    {
        auto& s = AppSettings::instance();
        QString family = s.value("LastConnectedRadioFamily").toString();
        if (family.isEmpty() && s.contains("AnanRxModeFilters"))
            family = QStringLiteral("anan");
        if (!family.isEmpty())
            m_radioModel.preselectBackendFamily(family);
    }

    // Start discovery — show amber indicator while waiting for connection
    if (m_titleBar) m_titleBar->setDiscovering(true);
    m_discovery.startListening();

    // Saved-radio autoconnect is controlled solely by AutoConnectToLastRadio for
    // both interactive and automation launches (#4421 restored this after #4401's
    // squash pulled in a later reconciliation; the AETHER_AUTOMATION_NO_AUTOCONNECT
    // override and its helper were removed application-wide).
    const bool autoConnectToLastRadio =
        AppSettings::instance().value("AutoConnectToLastRadio", "True").toString() == "True";
    const QString startupLastSerial =
        AppSettings::instance().value("LastConnectedRadioSerial").toString();
    // ANAN-100D port: no connection window, whatever is saved -- discovery
    // finds the radio and connects it (see maybeAutoConnectAnan()); the title
    // bar says what is happening.
    Q_UNUSED(startupLastSerial);
    m_connPanel->setStatusText("Looking for your radio…");
    setPanadapterConnectionAnimation(true, "Looking for your radio…");

    // Auto-connect to routed radios (probed, not broadcast-discovered)
    connect(m_connPanel, &ConnectionPanel::routedRadioFound,
            this, [this](const RadioInfo& info) {
        if (m_userDisconnected || m_radioModel.isConnected()) return;
        if (m_waitForUserStart) return;   // build 268: started by the operator
        // ANAN-100D port: the discovery path may already be connecting.
        if (m_radioModel.isConnectAttemptInFlight() || !m_autoConnectSerial.isEmpty())
            return;
        if (AppSettings::instance().value("AutoConnectToLastRadio", "True").toString() != "True")
            return;
        const QString lastSerial = AppSettings::instance()
            .value("LastConnectedRadioSerial").toString();
        if (!lastSerial.isEmpty() && info.serial == lastSerial) {
            if (!claimRadioLock(info.serial))   // build 1068; 1078: claimed
                return;
            QList<quint32> disconnectHandles;
            if (!confirmClientSlotAvailability(info, &disconnectHandles)) {
                m_userDisconnected = true;
                m_connPanel->setStatusText("Connection canceled");
                setPanadapterConnectionAnimation(false);
                return;
            }
            m_radioModel.setPendingClientDisconnects(disconnectHandles);
            qDebug() << "Auto-connecting to routed radio" << info.address.toString();
            m_connPanel->setStatusText("Auto-connecting…");
            setLinkState(LinkState::Connecting, radioLinkLabel(info));
            setPanadapterConnectionAnimation(true, "Connecting to radio…");
            m_radioModel.connectToRadio(info);
        }
    });

    // A startup auto-connect that gives up must hand the window back. The
    // no-saved-radio popup above is suppressed whenever LastConnectedRadioSerial
    // is set, so without this a saved radio that cannot be reached leaves the
    // "Looking for your radio…" overlay up forever with no offered way into the
    // connection dialog — the operator has to know the Settings menu item exists.
    connect(m_connPanel, &ConnectionPanel::startupConnectUnavailable,
            this, [this](const QString& reason) {
        // isConnected() is false for the whole handshake, so it cannot tell
        // "nothing is happening" from "another connect is already winning":
        // a routed HL2/ANAN saved by IP on the LAN is also found by broadcast
        // discovery, whose auto-connect starts first and makes the radio
        // answer the later directed probe as busy. That probe's report must
        // not tear down the live connect (see maybeAutoConnectToDiscoveredRadio).
        if (m_userDisconnected || m_radioModel.isConnected()
            || m_radioModel.isConnectAttemptInFlight()) {
            return;
        }
        setPanadapterConnectionAnimation(false);
        m_connPanel->setStatusText(reason);
        // show, not toggle: toggleConnectionDialog() would hide a dialog the
        // operator had already opened while the probe was still in flight.
        showConnectionDialog();
    });

    // Probe saved routed radio on startup
    {
        auto& s = AppSettings::instance();
        const QString routedIp = s.value("LastRoutedRadioIp").toString();
        if (!routedIp.isEmpty() && !m_userDisconnected && autoConnectToLastRadio) {
            m_connPanel->setStatusText("Looking for your radio…");
            setPanadapterConnectionAnimation(true, "Looking for your radio…");
            QTimer::singleShot(500, this, [this, routedIp] {
                m_connPanel->probeRadio(routedIp, /*restoreSavedFamily=*/true);
            });
        }
    }

    // Restore saved geometry from XML settings
    auto& s = AppSettings::instance();
    const QString geomB64 = s.value("MainWindowGeometry").toString();
    if (!geomB64.isEmpty()) {
        m_startupGeometryForFirstShow = QByteArray::fromBase64(geomB64.toLatin1());
        if (!m_startupGeometryForFirstShow.isEmpty()) {
            // No #4328 re-anchor here on purpose: the window is not mapped yet,
            // so the custom frame's real margins are not in effect.  showEvent()
            // always schedules reapplyStartupGeometryAfterShow() while this blob
            // is non-empty, and that pass supersedes this placement before the
            // user ever sees it.
            restoreGeometry(m_startupGeometryForFirstShow);
        }
    }
    const QString stateB64 = s.value("MainWindowState").toString();
    if (!stateB64.isEmpty()) {
        restoreState(QByteArray::fromBase64(stateB64.toLatin1()));
    }

    // Restore minimal mode AFTER full-window geometry has been applied.
    // Doing this earlier in the constructor caused toggleMinimalMode(true)
    // to snapshot the default startup rect into FullModeGeometry and to
    // restoreGeometry(MinimalModeGeometry) before the window had been
    // placed on the correct screen — visible on Windows with
    // FramelessWindowHint as a position drift each launch (DWM doesn't
    // cache the position the way it does with native chrome). (#2483)
    if (s.value("MinimalModeEnabled", "False").toString() == "True") {
        toggleMinimalMode(true);
        // Only swap to the minimal-mode blob when it actually exists.
        // MinimalModeGeometry is written by toggleMinimalMode(false) and by
        // closeEvent — never on first enable — so users upgrading from a build
        // that predated the #2483 save path can have MinimalModeEnabled=True
        // with no MinimalModeGeometry.  Overwriting unconditionally would wipe
        // the valid MainWindowGeometry blob with empty bytes and skip the
        // post-show screen restore entirely for exactly the multi-monitor
        // minimal-mode operators this fix targets. (#3319)
        const QByteArray minimalBlob = QByteArray::fromBase64(
            s.value("MinimalModeGeometryV2", "").toString().toLatin1());
        if (!minimalBlob.isEmpty()) {
            m_startupGeometryForFirstShow = minimalBlob;
        }
    }

    // Restore the Aetherial Audio Channel Strip if it was open on last
    // exit (#2301), once this window is shown: AetherTX is a CanonWindow
    // dialog, and shown before its parent is mapped a tiling compositor
    // takes it for a top-level window and tiles it (see showEvent()).
    m_restoreAetherialStripOnShow =
        s.value("AetherialStripVisible", "False").toString() == "True";
    // ANAN fork build 1242 (a user, 02.01: "an open AetherRX or TX window
    // could be remembered too, like the floating applets"). The windows'
    // own show/hide bookkeeping is overwritten when the program closes (the
    // windows go down with it), so the state is also taken in closeEvent(),
    // before anything closes, as AnanAetherRxOpen / AnanAetherTxOpen.
    if (s.contains(QStringLiteral("AnanAetherTxOpen")))
        m_restoreAetherialStripOnShow =
            s.value(QStringLiteral("AnanAetherTxOpen"), QStringLiteral("False")).toString() == QLatin1String("True");
    m_restoreAetherRxOnShow =
        s.value(QStringLiteral("AnanAetherRxOpen"), QStringLiteral("False")).toString() == QLatin1String("True");
    // Clear stale splitter state — layout has changed across versions.
    s.remove("SplitterState");
    // Force 4-pane sizing: CWX=0, DVK=0 (hidden), applet=260px, center=stretch.
    // Assign by widget identity rather than fixed slot index — buildUI may
    // have called setAppletPanelDockedLeft() which swaps m_panStack and
    // m_appletPanel in the splitter.  Hard-coding "size at index 2 = center,
    // size at index 3 = applet" silently mis-allocates on left-dock startup
    // (panstack squeezed to the right edge with a wide empty slot in the
    // middle).  PR #2733 fixed setAppletPanelDockedLeft itself but this
    // deferred resizer overwrites its work — same fix shape, second site. (#2704)
    QTimer::singleShot(0, this, [this]() {
        if (!m_splitter || !m_appletPanel || !m_panStack) return;
        const int total = m_splitter->width();
        if (total <= 0) return;
        const int appletW = m_appletPanel->maximumWidth();
        const int centerW = qMax(400, total - appletW);
        QList<int> sizes(m_splitter->count(), 0);
        for (int i = 0; i < m_splitter->count(); ++i) {
            QWidget* w = m_splitter->widget(i);
            if (w == centralPanWidget())  sizes[i] = centerW;
            else if (w == m_appletPanel)  sizes[i] = appletW;
        }
        m_splitter->setSizes(sizes);
    });

    // Restore the Memory dialog if it was open when the app last exited.
    QTimer::singleShot(0, this, [this]() {
        if (AppSettings::instance().value("MemoryDialogOpen", "False").toString() == "True")
            showMemoryDialog();
    });

    // Track last-seen version (used by Help → What's New)
    {
        auto& settings = AppSettings::instance();
        QString current = QCoreApplication::applicationVersion();
        if (settings.value("LastSeenVersion").toString() != current) {
            settings.setValue("LastSeenVersion", current);
            settings.save();
        }
    }
}

MainWindow::~MainWindow()
{
    // ANAN fork build 1141: the RTTY tuning scope reads m_rttyDecoder -- gone
    // before the member is (the children go only in ~QWidget, after it).
    delete m_rttyScope.data();
#ifdef HAVE_CW_RX_BACKENDS
    m_cwDecoder.stop();
#endif
    ShutdownTrace destructorTrace("main_window.destructor_body");
    qApp->removeEventFilter(this);

    // The Runtime Monitor reads m_memoryHistory, m_cpuHistory and
    // m_uiTickLagMeter, which are unique_ptr members and so are gone before
    // ~QObject deletes the dialog (a WA_DeleteOnClose child). Its destructor
    // does not touch them today; take the dialog down first so that a future
    // line in ~SystemInfoDialog() cannot turn into a use-after-free at exit
    // (#5427 review).
    delete m_systemInfoDialog;

    // The qApp::focusChanged lambda (MainWindow_Shortcuts.cpp) runs
    // releaseSliderShortcutLease(), which touches m_shortcutManager and the
    // m_sliderShortcutLease* members. Those are value members, so they are gone
    // by the time the QWidget base destructor's deleteChildren() clears focus on
    // a focused child and re-emits focusChanged. QObject's context auto-disconnect
    // only fires in ~QObject, which is later still. Sever it here (#4857).
    QObject::disconnect(qApp, &QApplication::focusChanged, this, nullptr);

    preparePanadapterUiForShutdown();

    // Stop the CWX sidetone keyer (its own worker thread) before AudioEngine is
    // torn down below — its onKeyDownChange callback touches m_audio->cwSidetone()
    // (#3623). reset() joins the worker, so no key edge can fire afterward.
    {
        ShutdownTrace trace("cwx.keyer.destroy");
        m_cwxLocalKeyer.reset();
    }

#ifdef HAVE_RADE
    if (m_radeSliceId >= 0)
        deactivateRADE();
#endif
    // Network diagnostics polls AudioEngine once per second. Destroy the
    // modeless dialog before the audio worker is torn down so no queued refresh
    // can read a dead audio object during application shutdown.
    if (m_networkDiagnosticsDialog) {
        delete m_networkDiagnosticsDialog.data();
        m_networkDiagnosticsDialog = nullptr;
    }
    delete m_networkDiagnosticsHistory;
    m_networkDiagnosticsHistory = nullptr;

    // Ax25HfPacketDecodeDialog::~Ax25HfPacketDecodeDialog calls
    // m_audio->setTncRxTapEnabled(false) via a raw AudioEngine pointer.
    // AudioEngine is freed below before Qt's deleteChildren() runs — same
    // UAF pattern as m_networkDiagnosticsDialog above. Tear it down now
    // while AudioEngine is still alive.
    if (m_ax25HfPacketDecodeDialog) {
        ShutdownTrace trace("ax25.dialog.destroy");
        delete m_ax25HfPacketDecodeDialog.data();
        m_ax25HfPacketDecodeDialog = nullptr;
    }

#ifdef HAVE_WEBSOCKETS
    // Stop TCI producers while both the model and audio consumer are alive.
    // The controller joins its I/O worker before AudioEngine teardown.
    if (m_appletPanel && m_appletPanel->tciApplet()) {
        m_appletPanel->tciApplet()->setTciServer(nullptr);
    }
    {
        ShutdownTrace trace("tci.server.destroy");
        m_session->shutdownTciServer();
    }
#endif

    // AudioEngine teardown (NnrFilter, SpectralNR) takes the FFTW planner
    // lock, which the NR2 wisdom worker holds for one FFTW_PATIENT plan at a
    // time. Cancel and join it first, so that wait happens here rather than
    // past the audio-thread join below (#6287). Cancel lands between plans.
    if (m_nr2WisdomThread) {
        ShutdownTrace trace("nr2.wisdom.join");
        if (m_nr2WisdomCancel) {
            m_nr2WisdomCancel->store(true);
        }
        QThread* wisdomThread = m_nr2WisdomThread;
        QObject::disconnect(wisdomThread, nullptr, this, nullptr);
        // Unbounded, unlike the 3 s joins below: a running FFTW plan can't be
        // interrupted, and deleting a running QThread aborts. 1 s only
        // decides whether the log marks the wait as an in-flight plan.
        if (!wisdomThread->wait(1000)) {
            trace.fail("fftw_plan_in_flight");
            wisdomThread->wait();
        }
        delete wisdomThread;
    }

    // Stop audio processing on the worker thread before destruction (#502).
    // Use BlockingQueuedConnection to ensure completion before we proceed.
    if (m_audio && m_audioThread && m_audioThread->isRunning()) {
        AudioEngine* audio = m_audio;
        {
            ShutdownTrace trace("audio.stop.invoke");
            QMetaObject::invokeMethod(audio, [audio]() {
                ShutdownTrace workerTrace("audio.stop.worker");
                audio->setNr2Enabled(false);
                audio->setRn2Enabled(false);
                audio->setNvAfxEnabled(false);
                audio->stopRxStream();
                audio->stopTxStream();
            }, Qt::BlockingQueuedConnection);
        }
        audio->deleteLater();
        // The joins wait without a ceiling while any thread holds an FFTW
        // planner lock (a cold WdspChannel::open(), Hl2Spectrum,
        // AnanPanAnalyzer, wisdom): ~AudioEngine needs it, and destroying a
        // running QThread aborts (#6287). Otherwise 3 s each, as before.
        {
            ShutdownTrace trace("audio.thread.join");
            m_audioThread->quit();
            if (!AudioEngine::joinThreadWhilePlannerBusy(*m_audioThread, 3000,
                                                         "audio.thread.join"))
                trace.fail("thread_join_timeout");
        }
    } else {
        delete m_audio;
    }
    if (m_audioThread && m_audioThread->isRunning()) {
        ShutdownTrace trace("audio.thread.join_retry");
        m_audioThread->quit();
        if (!AudioEngine::joinThreadWhilePlannerBusy(*m_audioThread, 3000,
                                                     "audio.thread.join_retry"))
            trace.fail("thread_join_timeout");
    }
    m_audio = nullptr;



    // Stop external controller thread (#502)
    if (m_extCtrlThread && m_extCtrlThread->isRunning()) {
        // Close serial port on its own thread before stopping it to avoid
        // the cross-thread QObject access crash (QSerialPort has thread affinity
        // to m_extCtrlThread; calling close() from main thread hits a fatal assert).
#ifdef HAVE_SERIALPORT
        {
            ShutdownTrace trace("controllers.serial.close");
            QMetaObject::invokeMethod(m_serialPort, [this] {
                ShutdownTrace workerTrace("controllers.serial.close.worker");
                m_serialPort->close();
            },
                                      Qt::BlockingQueuedConnection);
        }
        // Close FlexControlManager's QSerialPort synchronously on its thread
        // before the thread stops: deleteLater may not run before quit, and on
        // Windows the COM handle would stay held by the zombie process, blocking
        // other clients. Same for m_midiControl / m_hidEncoder below.
        if (m_flexControl) {
            ShutdownTrace trace("controllers.flex_control.close");
            QMetaObject::invokeMethod(m_flexControl, [this] {
                ShutdownTrace workerTrace("controllers.flex_control.close.worker");
                m_flexControl->close();
            },
                                      Qt::BlockingQueuedConnection);
        }
#endif
#ifdef HAVE_MIDI
        if (m_midiControl) {
            ShutdownTrace trace("controllers.midi.close");
            QMetaObject::invokeMethod(m_midiControl, [this] {
                ShutdownTrace workerTrace("controllers.midi.close.worker");
                m_midiControl->closePort();
            },
                                      Qt::BlockingQueuedConnection);
        }
#endif
#ifdef HAVE_HIDAPI
        if (m_hidEncoder) {
            ShutdownTrace trace("controllers.hid.close");
            QMetaObject::invokeMethod(m_hidEncoder, [this] {
                ShutdownTrace workerTrace("controllers.hid.close.worker");
                m_hidEncoder->close();
            },
                                      Qt::BlockingQueuedConnection);
        }
#endif
#ifdef HAVE_SERIALPORT
        if (m_serialPort) {
            m_serialPort->deleteLater();
        }
        if (m_flexControl) {
            m_flexControl->deleteLater();
        }
#endif
#ifdef HAVE_MIDI
        if (m_midiControl) {
            m_midiControl->deleteLater();
        }
#endif
        {
            ShutdownTrace trace("controllers.thread.join");
            m_extCtrlThread->quit();
            if (!m_extCtrlThread->wait(3000))
                trace.fail("thread_join_timeout");
        }
        // Delete ExtControllers objects synchronously after the thread stops.
        // deleteLater() races with quit() and can leave destructors unrun.
        // On macOS, UlanziDialMacOSManager::stop() calls
        // IOHIDManagerUnscheduleFromRunLoop(...GetMain()) which must run on the
        // main thread — calling it via BlockingQueuedConnection deadlocks because
        // the main thread is blocked waiting for the cross-thread call to return.
        // Safe to call directly here: the ExtControllers thread has stopped so
        // there is no race on m_dialBackend's state.
        if (m_dialBackend) {
            ShutdownTrace trace("controllers.dial.stop");
            m_dialBackend->stop();
        }
        delete m_dialBackend;
        m_dialBackend = nullptr;
#ifdef HAVE_HIDAPI
        delete m_hidEncoder;
        m_hidEncoder = nullptr;
#endif
    } else {
#ifdef HAVE_SERIALPORT
        delete m_serialPort;
        delete m_flexControl;
#endif
#ifdef HAVE_MIDI
        delete m_midiControl;
#endif
#ifdef HAVE_HIDAPI
        delete m_hidEncoder;
#endif
    }
#ifdef HAVE_SERIALPORT
    m_serialPort = nullptr;
    m_flexControl = nullptr;
#endif
#ifdef HAVE_MIDI
    m_midiControl = nullptr;
#endif
#ifdef HAVE_HIDAPI
    m_hidEncoder = nullptr;
#endif
}

// A DELIBERATE operator step change: push it to the active slice (or apply it
// on the client where there is no command plane), persist it, and toast it.
void MainWindow::applyOperatorTuningStep(int step)
{
    if (step <= 0)
        return;
    // Send step to radio for the active slice, or apply it on the client
    // where there is no command plane to carry it.
    if (auto* s = m_radioModel.slice(m_activeSliceId)) {
        SlicePresetRequest request;
        request.stepHz = step;
        m_radioModel.requestSlicePreset(s, request);
    }
    // Also save to AppSettings for SpectrumWidget scroll-to-tune
    auto& settings = AppSettings::instance();
    settings.setValue("TuningStepSize", QString::number(step));
    settings.save();
    QString stepStr;
    if (step >= 1000000)
        stepStr = QString("%1 MHz").arg(step / 1000000.0, 0, 'f', step % 1000000 ? 1 : 0);
    else if (step >= 1000)
        stepStr = QString("%1 kHz").arg(step / 1000.0, 0, 'f', step % 1000 ? 1 : 0);
    else
        stepStr = QString("%1 Hz").arg(step);
    statusBar()->showMessage(QString("Step: %1").arg(stepStr), 2000);
}

void MainWindow::preparePanadapterUiForShutdown()
{
    if (m_panadapterUiPreparedForShutdown) {
        return;
    }

    m_panadapterUiPreparedForShutdown = true;
    m_shuttingDown = true;

#ifdef AETHER_ASR_ENABLED
    // The pane owns Copy Assist's settings dialog. Retire its controller and
    // worker before pane destruction, while radio/audio objects remain alive.
    // Radio disconnect can otherwise notify a controller whose UI is gone.
    {
        ShutdownTrace trace("asr.controller.destroy");
        delete m_copyAssistController;
        m_copyAssistController = nullptr;
        m_copyAssistApplet = nullptr;
    }
#endif

    if (m_sHistoryExpireTimer) {
        m_sHistoryExpireTimer->stop();
        QObject::disconnect(m_sHistoryExpireTimer, nullptr, this, nullptr);
    }
    m_sHistoryData.clear();
    m_sHistoryPanState.clear();
    m_spectrogramBuffers.clear();

    if (m_layoutRestoreTimer) {
        m_layoutRestoreTimer->stop();
    }
    m_layoutRestoreUntilMs = 0;

    if (m_panStack) {
        m_panStack->setShuttingDown(true);
    }

    if (auto* stream = m_radioModel.panStream()) {
        QObject::disconnect(stream, nullptr, this, nullptr);
    }

    // Canvas windows first (phase 7): persist their geometry hints, flush
    // the workspace document, evict their widgets back to the stack/panel
    // — which still own them — and delete the windows explicitly (the
    // #2495 lesson: a floating top-level left to ~QWidget cleanup crashed
    // at exit).  Must precede the stack/container teardown below, which
    // assumes it can reach every applet.
    if (m_workspaceController) {
        m_workspaceController->prepareShutdown();
    }
    // The controller only knows OPEN windows; hidden ones (hide-and-keep)
    // and windows orphaned by disable() live solely in this map — sweep it
    // whole (red-team #4971 M1: disable-then-quit left every canvas window
    // to ~QWidget, the #2495 crash shape).  Their widgets were evicted
    // when they were hidden, so deletion here orphans nothing.
    for (auto it = m_workspaceWindows.begin(); it != m_workspaceWindows.end();
         ++it) {
        if (it.value()) {
            it.value()->prepareShutdown();
            delete it.value();
        }
    }
    m_workspaceWindows.clear();

    const QList<SpectrumWidget*> spectra = findChildren<SpectrumWidget*>();
    for (SpectrumWidget* spectrum : spectra) {
        if (spectrum) {
            spectrum->prepareForShutdown();
        }
    }

    if (m_panStack) {
        m_panStack->prepareShutdown();
    }
    m_panApplet = nullptr;
    m_cwDecoderApplet = nullptr;

    if (m_appletPanel && m_appletPanel->containerManager()) {
        m_appletPanel->containerManager()->prepareShutdown();
    }
}

namespace {

void setEditorFramelessMode(QWidget* editor, bool on)
{
    if (!editor) {
        return;
    }

    const QRect geom = editor->geometry();
    const bool wasVisible = editor->isVisible();
    Qt::WindowFlags flags = (editor->windowFlags() & ~Qt::WindowType_Mask) | Qt::Window;
    flags.setFlag(Qt::FramelessWindowHint, on);
    editor->setWindowFlags(flags);
    editor->setGeometry(geom);

    if (auto* titleBar = editor->findChild<QWidget*>("editorFramelessTitleBar")) {
        titleBar->setVisible(on);
    }
    if (wasVisible) {
        editor->show();
    }
}

void setDialogFramelessMode(QDialog* dialog, bool on)
{
    if (!dialog) {
        return;
    }

    const QRect geom = dialog->geometry();
    const bool wasVisible = dialog->isVisible();
    Qt::WindowFlags flags = (dialog->windowFlags() & ~Qt::WindowType_Mask) | Qt::Dialog;
    flags.setFlag(Qt::FramelessWindowHint, on);
    dialog->setWindowFlags(flags);
    if (wasVisible) {
        dialog->setGeometry(geom);
    }

    if (auto* titleBar = dialog->findChild<QWidget*>("editorFramelessTitleBar")) {
        titleBar->setVisible(on);
    }
    if (auto* titleBar = dialog->findChild<QWidget*>("framelessWindowTitleBar")) {
        titleBar->setVisible(on);
    }
    if (auto* bodyLayout = dialog->findChild<QVBoxLayout*>("reconnectDialogBodyLayout")) {
        bodyLayout->setContentsMargins(18, on ? 14 : 16, 18, 16);
    }
    if (wasVisible) {
        dialog->show();
    }
}

bool framelessWindowEnabled()
{
    return AppSettings::instance().value("FramelessWindow", "True").toString() == "True";
}

}

ClientEqEditor* MainWindow::ensureClientEqEditor()
{
    if (!m_clientEqEditor) {
        m_clientEqEditor = new ClientEqEditor(m_audio, this);
        setEditorFramelessMode(m_clientEqEditor, framelessWindowEnabled());
        connect(m_clientEqEditor, &ClientEqEditor::bypassToggled,
                this, [this](ClientEqApplet::Path path, bool bypassed) {
            if (!m_appletPanel) return;
            if (path == ClientEqApplet::Path::Tx) {
                // TX applet visibility is independent of bypass state.
                if (m_appletPanel->clientEqTxApplet())
                    m_appletPanel->clientEqTxApplet()->refreshEnableFromEngine();
            } else {
                if (m_appletPanel->clientEqRxApplet())
                    m_appletPanel->clientEqRxApplet()->refreshEnableFromEngine();
                m_appletPanel->setAppletVisible("CEQ-RX", !bypassed);
            }
            if (m_appletPanel->clientChainApplet())
                m_appletPanel->clientChainApplet()->refreshFromEngine();
        });
        // Push current TX + RX filter cutoffs so the dashed guide lines
        // render immediately when the editor opens — the cutoff-change
        // wiring in the MainWindow ctor only fires on subsequent changes.
        const auto& tx = m_radioModel.transmitModel();
        m_clientEqEditor->setTxFilterCutoffs(tx.txFilterLow(), tx.txFilterHigh());
        pushRxFilterCutoffsToEq();

        // Cutoff-line drag → write to the radio.  Shared with the strip's
        // embedded EQ panel via MainWindow::onEqCutoffsDragRequested.
        connect(m_clientEqEditor, &ClientEqEditor::cutoffsDragRequested,
                this, &MainWindow::onEqCutoffsDragRequested);
    }
    return m_clientEqEditor;
}

void MainWindow::onTxChainStageEnabledChanged(
    AudioEngine::TxChainStage stage, bool /*enabled*/)
{
    // Refresh the matching docked applet's enable indicator.  Applet
    // visibility is independent of bypass state for TX chain DSPs.
    if (stage == AudioEngine::TxChainStage::Eq) {
        if (m_appletPanel->clientEqApplet())
            m_appletPanel->clientEqApplet()->refreshEnableFromEngine();
    } else if (stage == AudioEngine::TxChainStage::Comp) {
        if (m_appletPanel->clientCompApplet())
            m_appletPanel->clientCompApplet()->refreshEnableFromEngine();
    } else if (stage == AudioEngine::TxChainStage::Gate) {
        if (m_appletPanel->clientGateApplet())
            m_appletPanel->clientGateApplet()->refreshEnableFromEngine();
    } else if (stage == AudioEngine::TxChainStage::DeEss) {
        if (m_appletPanel->clientDeEssApplet())
            m_appletPanel->clientDeEssApplet()->refreshEnableFromEngine();
    } else if (stage == AudioEngine::TxChainStage::Tube) {
        if (m_appletPanel->clientTubeApplet())
            m_appletPanel->clientTubeApplet()->refreshEnableFromEngine();
    } else if (stage == AudioEngine::TxChainStage::Enh) {
        if (m_appletPanel->clientPuduApplet())
            m_appletPanel->clientPuduApplet()->refreshEnableFromEngine();
    } else if (stage == AudioEngine::TxChainStage::Reverb) {
        if (m_appletPanel->clientReverbApplet())
            m_appletPanel->clientReverbApplet()->refreshEnableFromEngine();
    }
    // Cross-paint: nudge whichever chain widget didn't initiate the
    // change.  Engine state is the source of truth — both widgets read
    // from it on paint, so a plain update() is enough.
    if (m_appletPanel && m_appletPanel->clientChainApplet())
        m_appletPanel->clientChainApplet()->refreshFromEngine();
    if (m_aetherialStrip)
        m_aetherialStrip->refreshChainPaint();
}

void MainWindow::onEqCutoffsDragRequested(ClientEqApplet::Path path,
                                          int audioLo, int audioHi)
{
    if (path == ClientEqApplet::Path::Tx) {
        const RadioCapabilities caps = m_radioModel.backendCapabilities();
        if (m_radioModel.isConnected() && !caps.hasTxFilterControls) {
            return;
        }
        auto& txm = m_radioModel.transmitModel();
        if (audioLo != txm.txFilterLow())  txm.setTxFilterLow(audioLo);
        if (audioHi != txm.txFilterHigh()) txm.setTxFilterHigh(audioHi);
        return;
    }
    // RX: convert audio-domain Hz back to slice filter offsets based on
    // the active slice's mode.
    auto* s = activeSlice();
    if (!s) return;
    const QString mode = s->mode();
    int lo = audioLo;
    int hi = audioHi;
    if (mode == "LSB" || mode == "DIGL" || mode == "FDVL") {
        // Lower-sideband: filter offsets are negative; the audio low edge
        // maps to the high (closest-to-zero) offset and vice versa. FDVL
        // included since #3434 stores it canonically negative — the old
        // pass-through sent positives that flip-flopped the overlay per
        // drag step against the mirrored radio echo.
        lo = -audioHi;
        hi = -audioLo;
    } else if (mode == "AM" || mode == "SAM" || mode == "FM"
            || mode == "NFM" || mode == "DFM" || mode == "DSB") {
        // Symmetric around carrier — only audio_high meaningfully
        // controls bandwidth; audio_low is fixed at 0.
        lo = -audioHi;
        hi =  audioHi;
    }
    // USB / DIGU / FDV / CW / RTTY / others: audio domain matches slice
    // domain directly — pass through.
    s->setFilterWidth(lo, hi);
}

ClientGateEditor* MainWindow::ensureClientGateEditor()
{
    if (!m_clientGateEditor) {
        m_clientGateEditor = new ClientGateEditor(m_audio, this);
        setEditorFramelessMode(m_clientGateEditor, framelessWindowEnabled());
        connect(m_clientGateEditor, &ClientGateEditor::bypassToggled,
                this, [this](ClientGateEditor::Side side, bool bypassed) {
            if (!m_appletPanel) return;
            if (side == ClientGateEditor::Side::Tx) {
                // TX applet visibility is independent of bypass state.
                if (m_appletPanel->clientGateTxApplet())
                    m_appletPanel->clientGateTxApplet()->refreshEnableFromEngine();
            } else {
                if (m_appletPanel->clientGateRxApplet())
                    m_appletPanel->clientGateRxApplet()->refreshEnableFromEngine();
                m_appletPanel->setAppletVisible("GATE-RX", !bypassed);
            }
            if (m_appletPanel->clientChainApplet())
                m_appletPanel->clientChainApplet()->refreshFromEngine();
        });
    }
    return m_clientGateEditor;
}

ClientCompEditor* MainWindow::ensureClientCompEditor()
{
    if (!m_clientCompEditor) {
        m_clientCompEditor = new ClientCompEditor(m_audio, this);
        setEditorFramelessMode(m_clientCompEditor, framelessWindowEnabled());
        connect(m_clientCompEditor, &ClientCompEditor::bypassToggled,
                this, [this](ClientCompEditor::Side side, bool bypassed) {
            if (!m_appletPanel) return;
            if (side == ClientCompEditor::Side::Tx) {
                // TX applet visibility is independent of bypass state.
                if (m_appletPanel->clientCompTxApplet())
                    m_appletPanel->clientCompTxApplet()->refreshEnableFromEngine();
            } else {
                if (m_appletPanel->clientCompRxApplet())
                    m_appletPanel->clientCompRxApplet()->refreshEnableFromEngine();
                m_appletPanel->setAppletVisible("CMP-RX", !bypassed);
            }
            if (m_appletPanel->clientChainApplet())
                m_appletPanel->clientChainApplet()->refreshFromEngine();
        });
    }
    return m_clientCompEditor;
}

ClientTubeEditor* MainWindow::ensureClientTubeEditor()
{
    if (!m_clientTubeEditor) {
        m_clientTubeEditor = new ClientTubeEditor(m_audio, this);
        setEditorFramelessMode(m_clientTubeEditor, framelessWindowEnabled());
        connect(m_clientTubeEditor, &ClientTubeEditor::bypassToggled,
                this, [this](ClientTubeEditor::Side side, bool bypassed) {
            if (!m_appletPanel) return;
            if (side == ClientTubeEditor::Side::Tx) {
                // TX applet visibility is independent of bypass state.
                if (m_appletPanel->clientTubeTxApplet())
                    m_appletPanel->clientTubeTxApplet()->refreshEnableFromEngine();
            } else {
                if (m_appletPanel->clientTubeRxApplet())
                    m_appletPanel->clientTubeRxApplet()->refreshEnableFromEngine();
                m_appletPanel->setAppletVisible("TUBE-RX", !bypassed);
            }
            if (m_appletPanel->clientChainApplet())
                m_appletPanel->clientChainApplet()->refreshFromEngine();
        });
    }
    return m_clientTubeEditor;
}

ClientPuduEditor* MainWindow::ensureClientPuduEditor()
{
    if (!m_clientPuduEditor) {
        m_clientPuduEditor = new ClientPuduEditor(m_audio, this);
        setEditorFramelessMode(m_clientPuduEditor, framelessWindowEnabled());
        connect(m_clientPuduEditor, &ClientPuduEditor::bypassToggled,
                this, [this](ClientPuduEditor::Side side, bool bypassed) {
            if (!m_appletPanel) return;
            if (side == ClientPuduEditor::Side::Tx) {
                // TX applet visibility is independent of bypass state.
                if (m_appletPanel->clientPuduTxApplet())
                    m_appletPanel->clientPuduTxApplet()->refreshEnableFromEngine();
            } else {
                if (m_appletPanel->clientPuduRxApplet())
                    m_appletPanel->clientPuduRxApplet()->refreshEnableFromEngine();
                m_appletPanel->setAppletVisible("PUDU-RX", !bypassed);
            }
            if (m_appletPanel->clientChainApplet())
                m_appletPanel->clientChainApplet()->refreshFromEngine();
        });
    }
    return m_clientPuduEditor;
}

AetherRxDialog* MainWindow::ensureAetherRxDialog()
{
    // A CanonWindow (style guide, RFC #6226): always frameless and not a
    // PersistentDialog, so it's created or raised directly, like Network
    // Diagnostics.
    const bool wasFresh = !m_rxDialog;
    if (wasFresh) {
        auto* dlg = new AetherRxDialog(m_audio, this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        m_rxDialog = dlg;
    }
    // ANAN fork build 620 (operator, 22.11: "when AetherRX opens, by any
    // route, some small window and a frame show for a split second, vanish,
    // and then the window opens"). The window was shown first and wired
    // after, so it went on screen half-built and changed under the eye. A
    // fresh window is now wired completely and shown at the end, and it
    // stays transparent until its first frame is painted
    // (CanonWindow::setRevealAfterFirstPaint).
    if (wasFresh) {
        if (auto* w = m_rxDialog->widget()) wireAetherDspWidget(w);
        // The EQ page's width buttons: turn a labelled width into the passband
        // that width means in this mode, through the same rule the VFO's filter
        // grid uses, and send it to the slice.
        // Dragging an edge on the EQ canvas retunes the receive filter, through
        // the same handler the docked applet and the floating editor use.
        // The AetherNR checkbox restoring NR2: same FFTW-wisdom prep the
        // method buttons inside the page already route through (#2275).
        connect(m_rxDialog, &AetherRxDialog::nr2EnableWithWisdomRequested,
                this, &MainWindow::enableNr2WithWisdom);
        connect(m_rxDialog, &AetherRxDialog::cutoffsDragRequested,
                this, &MainWindow::onEqCutoffsDragRequested);
        connect(m_rxDialog, &AetherRxDialog::rxFilterWidthRequested,
                this, [this](int widthHz) {
            auto* s = activeSlice();
            if (!s) return;
            const ModeFilters::Edges edges = ModeFilters::edgesForWidth(
                s->mode(), widthHz,
                {s->diguOffset(), s->diglOffset(), s->rttyShift()});
            s->setFilterWidth(edges.lo, edges.hi);
        });
        // REC / PLAY: the same routing as the VFO flag's record and play
        // buttons (MainWindow_Wiring.cpp, wireVfoWidget) -- client-side to
        // the QSO recorder, radio-side to the slice -- except this window is
        // not pinned to one slice, so radio-side goes to whichever slice is
        // active. The recorder can refuse to start (#4629), so the button is
        // set from what it actually did, never from the click.
        const auto clientSide = [this] {
            return m_qsoRecorder->recordsOnClientNow();
        };
        connect(m_rxDialog, &AetherRxDialog::recordToggled,
                this, [this, clientSide](bool on) {
            if (clientSide()) {
                if (on) m_qsoRecorder->startRecording();
                else    m_qsoRecorder->stopRecording();
            } else if (auto* sl = activeSlice()) {
                sl->setRecordOn(on);
            }
            syncAetherRxRecordButtons();
        });
        connect(m_rxDialog, &AetherRxDialog::playToggled,
                this, [this, clientSide](bool on) {
            if (clientSide()) {
                if (on) m_qsoRecorder->startPlayback();
                else    m_qsoRecorder->stopPlayback();
            } else if (auto* sl = activeSlice()) {
                sl->setPlayOn(on);
            }
            syncAetherRxRecordButtons();
        });
        // Every recorder transition, including the error path that never
        // emits recordingStopped, re-reads the recorder rather than trusting
        // the last click.
        connect(m_qsoRecorder, &QsoRecorder::recordingStarted, m_rxDialog,
                [this](const QString&) { syncAetherRxRecordButtons(); });
        connect(m_qsoRecorder, &QsoRecorder::recordingStopped, m_rxDialog,
                [this](const QString&, int) { syncAetherRxRecordButtons(); });
        connect(m_qsoRecorder, &QsoRecorder::recordingError, m_rxDialog,
                [this](const QString&) { syncAetherRxRecordButtons(); });
        connect(m_qsoRecorder, &QsoRecorder::playbackStarted, m_rxDialog,
                [this]() { syncAetherRxRecordButtons(); });
        connect(m_qsoRecorder, &QsoRecorder::playbackStopped, m_rxDialog,
                [this]() { syncAetherRxRecordButtons(); });
        syncAetherRxRecordButtons();

        // "TX Playback" on PLAY's context menu. The transmit input is
        // captured here, at the operator's click, and carried into the
        // session -- the same boundary the AX.25 send button uses. The
        // bridge reaches the same routine through the registered keying
        // action, with its own controller, and only under
        // AETHER_AUTOMATION_ALLOW_TX: it resolves actions on a QMenu while
        // that menu is open, which the context menu is during exec().
        if (!m_rxPlaybackTx) {
            m_rxPlaybackTx = std::make_unique<RxPlaybackTransmitter>(&m_radioModel, m_audio, this);
            connect(m_rxPlaybackTx.get(), &RxPlaybackTransmitter::finished,
                    this, [this](bool aborted, const QString& reason) {
                statusBar()->showMessage(
                    aborted ? tr("TX Playback stopped: %1.").arg(reason)
                            : tr("TX Playback finished."), 4000);
            });
        }
        connect(m_rxPlaybackTx.get(), &RxPlaybackTransmitter::activeChanged,
                m_rxDialog, &AetherRxDialog::setTxPlaybackActive);
        m_rxDialog->setTxPlaybackActive(m_rxPlaybackTx->active());
        connect(m_rxDialog, &AetherRxDialog::txPlaybackTriggered, this, [this] {
            if (m_rxPlaybackTx && m_rxPlaybackTx->active()) {
                m_rxPlaybackTx->abort(tr("stopped by the operator"));
                return;
            }
            const std::shared_ptr<TxController> controller = m_radioModel.localTxController();
            if (!controller || !controller->valid()) {
                statusBar()->showMessage(
                    tr("TX Playback: no transmit control is available right now."), 4000);
                return;
            }
            toggleRxPlaybackTransmit(
                controller->captureProgram(TxController::Activity::Mox).request());
        });
        registerTxKeyingAction(m_rxDialog->txPlaybackAction(),
            [this](const std::shared_ptr<TxController>& controller,
                   const QString& action, const QString&) -> TxKeyingAction::Prepared {
            if (action != QLatin1String("trigger") || !controller
                || !controller->belongsTo(&m_radioModel)) {
                return {};
            }
            const TxCoordinator::Request input =
                controller->captureProgram(TxController::Activity::Mox).request();
            return [this, input] { toggleRxPlaybackTransmit(input); };
        });
        // Seed the EQ page with the filter it is looking at right now, rather
        // than leaving it blank until the next slice change pushes one.
        pushRxFilterCutoffsToEq();
    }
    m_rxDialog->show();
    m_rxDialog->raise();
    m_rxDialog->activateWindow();
    return m_rxDialog.data();
}

void MainWindow::toggleRxPlaybackTransmit(const TxCoordinator::Request& input)
{
    if (!m_rxPlaybackTx) return;
    if (m_rxPlaybackTx->active()) {
        m_rxPlaybackTx->abort(tr("stopped by the operator"));
        return;
    }
    if (!m_qsoRecorder || !m_qsoRecorder->hasLastRecording()) {
        statusBar()->showMessage(
            tr("TX Playback: nothing has been recorded on this client yet."), 4000);
        return;
    }
    // The same file cannot go to the speakers and the transmitter at once.
    if (m_qsoRecorder->isPlaying()) m_qsoRecorder->stopPlayback();
    // Decode only the portion we can send. A finalized QSO can be much
    // longer than the TX cap or the ordinary full-file playback budget.
    const int capSecs = std::max(1,
        AppSettings::instance().value("QsoRecordingIdleTimeout", "120").toInt());
    const QAudioFormat format = RxPlaybackTransmitter::wireFormat();
    const qint64 capFrames = std::min<qint64>(
        static_cast<qint64>(capSecs) * format.sampleRate(), kQsoPlaybackMaxFrames);
    QString why;
    std::optional<QByteArray> pcm = m_qsoRecorder->lastRecordingPcm(
        format, &why, capFrames, true);
    if (!pcm) {
        qCWarning(lcAudio) << "TX Playback refused:" << why;
        statusBar()->showMessage(tr("TX Playback: %1.").arg(why), 4000);
        return;
    }
    // The idle timeout is the operator's TX playback duration cap too.
    if (pcm->size() == capFrames * format.bytesPerFrame()) {
        statusBar()->showMessage(
            tr("TX Playback: sending up to the first %1 s of the recording.")
                .arg(capFrames / format.sampleRate()), 6000);
    }
    if (!m_rxPlaybackTx->start(*pcm, activeSlice(), input, &why)) {
        qCWarning(lcAudio) << "TX Playback refused:" << why;
        statusBar()->showMessage(tr("TX Playback: %1.").arg(why), 4000);
    }
}

void MainWindow::syncAetherRxRecordButtons()
{
    if (!m_rxDialog) return;
    const bool clientSide = m_qsoRecorder && m_qsoRecorder->recordsOnClientNow();
    if (clientSide) {
        m_rxDialog->setRecordOn(m_qsoRecorder && m_qsoRecorder->isRecording());
        m_rxDialog->setPlayOn(m_qsoRecorder && m_qsoRecorder->isPlaying());
        m_rxDialog->setPlayEnabled(m_qsoRecorder && m_qsoRecorder->hasLastRecording());
        return;
    }
    auto* sl = activeSlice();
    m_rxDialog->setRecordOn(sl && sl->recordOn());
    m_rxDialog->setPlayOn(sl && sl->playOn());
    m_rxDialog->setPlayEnabled(sl && sl->playEnabled());
}

void MainWindow::toggleAetherRxDialog()
{
    // Sibling of toggleAetherialStrip(): the per-slice DSP-tab ADSP button is a
    // toggle, not a one-way launcher (#3877).  When the dialog is already up,
    // close() deletes it (WA_DeleteOnClose) and clears the QPointer; the next
    // press re-creates and re-wires through ensureAetherRxDialog().
    if (m_rxDialog && m_rxDialog->isVisible())
        m_rxDialog->close();
    else
        ensureAetherRxDialog();
}

#ifdef HAVE_MQTT
void MainWindow::showMqttSettingsDialog()
{
    const bool wasFresh = !m_mqttSettingsDialog;
    showOrRaisePersistent(m_mqttSettingsDialog);
    if (!wasFresh || !m_mqttSettingsDialog)
        return;

    connect(m_mqttSettingsDialog, &MqttSettingsDialog::settingsSaved,
            this, [this](const QString& password) {
        if (!m_appletPanel || !m_appletPanel->mqttApplet())
            return;
        auto* mqttApplet = m_appletPanel->mqttApplet();
        mqttApplet->setCachedPassword(password);
        mqttApplet->refreshSettings();
        if (m_mqttClient) {
            m_mqttClient->setSubscriptions(mqttSubscriptionTopics(mqttApplet->topicConfig()));
        }
    });
}

void MainWindow::publishCwDecodeMqtt(const QString& text, float cost, bool rx)
{
    if (!m_mqttClient) return;
    if (!isMqttTopicEnabled(QString::fromLatin1(kCwDecodeTopic))) return;
    // No CW panel active → nothing is displayed → don't publish.
    if (!m_cwDecoderApplet || cost >= m_cwDecoderApplet->cwCostThreshold())
        return;
    // Mirror panel normalization: \n → space; drop whitespace-only TX chunks.
    QString clean = text;
    clean.replace(QLatin1Char('\n'), QLatin1Char(' '));
    if (!rx && clean.trimmed().isEmpty()) return;
    QJsonObject obj;
    obj[QStringLiteral("text")] = clean;
    obj[QStringLiteral("rx")]   = rx;
    if (auto* s = activeSlice(); s && s->frequency() > 0.0)
        obj[QStringLiteral("freq")] = s->frequency();
    if (rx) {
        if (m_cwLastPitchHz  > 0.0f) obj[QStringLiteral("pitch_hz")]  = m_cwLastPitchHz;
        if (m_cwLastSpeedWpm > 0.0f) obj[QStringLiteral("speed_wpm")] = m_cwLastSpeedWpm;
    } else {
        const auto& tm = m_radioModel.transmitModel();
        if (tm.cwPitch() > 0) obj[QStringLiteral("pitch_hz")]  = tm.cwPitch();
        if (tm.cwSpeed() > 0) obj[QStringLiteral("speed_wpm")] = tm.cwSpeed();
    }
    m_mqttClient->publish(QString::fromLatin1(kCwDecodeTopic),
                          QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

// Re-read whether this backend reports drive back off the wire, and cache it for
// publishRadioStateMqtt(). Called on the connect edge and on backendRebuilt(),
// which between them cover every way the answer can change — a family switch
// takes the second path and never emits the first (#5733 review).
void MainWindow::refreshRadioStateDriveAuthority()
{
    const RadioCapabilities caps = m_radioModel.backendCapabilities();
    m_radioStateDriveIsReadback =
        caps.transmitDriveControl
        && caps.transmitDriveControl->authority == SliceFrequencyControl::Authority::Radio;
}

void MainWindow::publishRadioStateMqtt()
{
    if (!m_mqttClient) return;
    if (!isMqttTopicEnabled(QString::fromLatin1(kRadioStateTopic))) return;
    // A vanished radio ends the CWX send, so publish the disconnect directly
    // instead of waiting out the 1 s end-of-send debounce. Do NOT tear down the
    // CWX state: m_cwxTxEndTimer's handler alone restores the operator's WPM and
    // pitch, and m_cwxSavedWpm is re-captured only while !m_cwxTransmitting. Arm
    // the timer here, since isConnected() is already false in onDisconnected()
    // and the gate below can no longer arm it.
    const bool radioGone = !m_radioModel.isConnected();
    if (m_cwxTransmitting && radioGone && !m_cwxTxEndTimer.isActive()) {
        m_cwxTxEndTimer.start(1000);
    }
    if (m_cwxTransmitting && !radioGone) {
        if (!m_radioModel.isRadioTransmitting()) {
            m_cwxTxEndTimer.start(1000);  // might be done; confirm after 1 s silence
            return;
        }
        m_cwxTxEndTimer.stop();           // element started — not done yet
        if (m_cwxPublishedTxTrue) return;
        m_cwxPublishedTxTrue = true;
    }
    // No early return on a missing slice (#5518). `drive`/`max_power_level` are
    // RADIO-level properties, and the consumer this topic grew them for is an
    // amplifier interlock that must be able to read power on a freshly connected
    // radio before any slice exists. The slice fields simply go absent; the
    // builder owns that conditionality and the test drives it directly.
    MqttRadioStateInputs in;
    in.connected     = m_radioModel.isConnected();
    in.transmitting  = m_radioModel.isRadioTransmitting();
    // Slice fields only while the radio is up. They are retired on the same edge
    // as the power fields, so a disconnect message does not hand the next
    // session the dead radio's frequency alongside connected:false (#5733).
    if (in.connected) {
        if (auto* s = activeSlice()) {
            in.haveSlice          = true;
            in.sliceLetter        = s->letter();
            in.sliceFrequencyMhz  = s->frequency();
            in.sliceMode          = s->mode();
        }
    }
    const auto& tm = m_radioModel.transmitModel();
    in.haveTransmitStatus = tm.haveTransmitStatus();
    in.drive              = tm.rfPower();
    in.haveMaxPowerLevel  = tm.haveMaxPowerLevel();
    in.maxPowerLevel      = tm.maxPowerLevel();
    // Per-message, not per-backend: the capability says drive CAN be confirmed
    // on this radio, rfPowerIsFromRadio() says this VALUE has been (Principle II).
    // m_radioStateDriveIsReadback caches the capability half at the connect edge
    // — backendCapabilities() returns by value and this path runs on every PTT
    // transition, which in CW break-in is every element.
    in.driveIsReadback    = m_radioStateDriveIsReadback && tm.rfPowerIsFromRadio();
    m_mqttClient->publish(QString::fromLatin1(kRadioStateTopic),
                          QJsonDocument(buildMqttRadioStatePayload(in))
                              .toJson(QJsonDocument::Compact));
}
#endif

RadioSetupDialog* MainWindow::openRadioSetupPage(const QString& page)
{
    const QString prevComp = m_radioModel.audioCompressionParam();
    const bool wasFresh = !m_radioSetupDialog;
    // A canon workspace window: created directly rather than through
    // showOrRaisePersistent(), which would apply View → Frameless Window.
    if (wasFresh) {
        auto* dlg = new RadioSetupDialog(&m_radioModel, m_audio,
                                         &m_tgxlConn, &m_pgxlConn, &m_antennaGenius,
                                         &m_acomConn, &m_speConn,
                                         &m_vkampConn, &m_lpMeterConn, &m_kpa1500Conn, &m_kpa500Conn,
                                         this, &m_kat500Model, &m_kxpa100Model, &m_rfkitConn);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setBandPlanManager(m_bandPlanMgr);   // build 378: the transmit region selector
        if (m_titleBar)
            dlg->setRadioTabSource(m_titleBar->radioTabBar());   // build 1093, before any page is built
        m_radioSetupDialog = dlg;
    }
    m_radioSetupDialog->show();
    m_radioSetupDialog->raise();
    m_radioSetupDialog->activateWindow();
    if (wasFresh && m_radioSetupDialog)
        wireRadioSetupDialogSignals(m_radioSetupDialog, prevComp);
    if (m_radioSetupDialog && !page.isEmpty())
        m_radioSetupDialog->selectTab(page);
    return m_radioSetupDialog;
}

void MainWindow::wireRadioSetupDialogSignals(RadioSetupDialog* dlg, const QString& prevComp)
{
    if (!dlg) return;
    // Build 1093: Radio Setup -> Network runs the title bar's radio list —
    // the same start / stop, new search and direct addresses.
    if (RadioTabBar* bar = m_titleBar ? m_titleBar->radioTabBar() : nullptr) {
        connect(dlg, &RadioSetupDialog::radioStartStopRequested, this,
                [this](const QString& radioId) { emit m_titleBar->radioTabActivated(radioId); });
        connect(dlg, &RadioSetupDialog::radioRescanRequested, this,
                [bar]() { emit bar->rescanRequested(); });
        connect(dlg, &RadioSetupDialog::radioAddressRequested, this,
                [bar](const QString& address) { emit bar->manualAddressRequested(address); });
    }
    // Removing a row hides its applet button immediately; otherwise the button
    // stays until the next presence change. The AG button is kept when an AG
    // is still connected or discovered through another path.
    connect(dlg, &RadioSetupDialog::peripheralRemoved, this, [this](const QString& id) {
        if (id == QLatin1String("shackswitch")) {
            m_appletPanel->setShackSwitchVisible(false);
        } else if (id == QLatin1String("ag")) {
            const auto discovered = m_antennaGenius.discoveredDevices();
            const bool agPresent = (m_antennaGenius.isConnected()
                    && !AntennaGeniusModel::isShackSwitch(m_antennaGenius.connectedDevice()))
                || std::any_of(discovered.begin(), discovered.end(),
                               [](const AgDeviceInfo& d) { return !AntennaGeniusModel::isShackSwitch(d); });
            if (!agPresent) {
                m_appletPanel->setAgVisible(false);
            }
        }
    });
    connect(dlg, &RadioSetupDialog::ananPowerMaxLevelChanged, this, [this] {
        if (m_updatePowerScale)   // build 711
            m_updatePowerScale();
    });
    connect(dlg, &RadioSetupDialog::txBandSettingsRequested,
            m_txBandAction, &QAction::trigger);
    // Agent automation bridge toggle (#3646). The dialog persists the click as
    // the operator's intent; the async bind outcome then corrects it (#4181,
    // AutomationBridgeSettings::recordStartOutcome()). AETHER_AUTOMATION
    // force-enables at launch and the dialog disables the toggle in that
    // case, so a stop request can't arrive for an env-forced bridge.
    connect(dlg, &RadioSetupDialog::automationBridgeToggled, this, [this](bool on) {
        if (on) {
            // startAutomationBridge() only reports that the start was
            // *initiated* — the bind happens later, in the async token-read
            // callback — so the outcome comes back over
            // automationBridgeStartResult below, not from this return value.
            startAutomationBridge();
        } else {
            stopAutomationBridge();
        }
    });
    // Reconcile the Network-tab toggle with what
    // the socket actually did (#4181). `dlg` is the context object, so this
    // auto-disconnects when the modeless dialog is destroyed.
    connect(this, &MainWindow::automationBridgeStartResult, dlg,
            [dlg](bool ok) { dlg->reportAutomationBridgeStartResult(ok); });
    connect(dlg, &RadioSetupDialog::automationBridgeTokenRotated, this,
            [this](const QString& tok) { setAutomationBridgeToken(tok); });
    connect(dlg, &RadioSetupDialog::automationBridgeTxAllowedChanged, this,
            [this](bool allowed) { setAutomationTxAllowed(allowed); });
    connect(dlg, &RadioSetupDialog::automationBridgeReadOnlyChanged, this,
            [this](bool readOnly) { setAutomationReadOnly(readOnly); });
    // serialSettingsChanged is the "external-device settings changed" signal in
    // practice — the dialog emits it for serial-port, FlexControl, Ulanzi-dial,
    // and HID-encoder edits. The Ulanzi/HID branches below run regardless of
    // HAVE_SERIALPORT because those backends exist on all platforms (#3257).
    connect(dlg, &RadioSetupDialog::serialSettingsChanged, this, [this]() {
#ifdef HAVE_SERIALPORT
        QMetaObject::invokeMethod(m_serialPort, [this] { m_serialPort->loadSettings(); });
        auto& fcs = AppSettings::instance();
        const bool fcOpen = fcs.value("FlexControlOpen", "False").toString() == "True";
        const QString fcPort = fcs.value("FlexControlPort").toString();
        const bool fcInvert = fcs.value("FlexControlInvertDir", "False").toString() == "True";
        QMetaObject::invokeMethod(m_flexControl, [this, fcOpen, fcPort, fcInvert] {
            // close() is called unconditionally, never gated on isOpen(): after
            // a port drop the driver is closed but still *wants* the port and is
            // retrying, and close() is the only thing that clears that. Gating
            // on isOpen() would let the driver reclaim a device the operator
            // had just switched off here. close() is idempotent. (#4574)
            if (fcOpen) {
                if (fcPort.isEmpty()) {
                    m_flexControl->close();
                } else if (!m_flexControl->isOpen() || m_flexControl->portName() != fcPort) {
                    m_flexControl->close();
                    m_flexControl->open(fcPort);
                }
            } else {
                m_flexControl->close();
            }
            m_flexControl->setInvertDirection(fcInvert);
        });
        if (m_flexControlDialog)
            m_flexControlDialog->refreshButtonActions();
        syncFlexControlIndicatorForSettings();
#endif
        // External-device enable evaluation. start()/loadSettings() are
        // idempotent (each guards against re-open), so re-firing them when
        // unrelated settings change is harmless. Toggling the HID checkbox
        // from off → on is the moment the OS TCC prompt fires — with user
        // context — instead of every launch (#3257).
        applyUlanziDialEnabled();
#ifdef HAVE_HIDAPI
        auto& s = AppSettings::instance();
        if (m_hidEncoder &&
            s.value("HidEncoderEnabled", "False").toString() == "True") {
            QMetaObject::invokeMethod(m_hidEncoder, [this] {
                m_hidEncoder->loadSettings();
            });
        }
        refreshStreamDeckLabels();
#endif
    });
#ifdef HAVE_SERIALPORT
    dlg->setFlexControlConnectionStatus(
        m_flexControlConnected,
        m_flexControlConnected && m_flexControl ? m_flexControl->portName() : QString());
#endif
    // VK3AMP hardware variant changed in Peripherals settings -- rescale
    // the live forward-power gauge to match (see RadioSetupDialog.h's own
    // doc comment on vkampVariantChanged).
    connect(dlg, &RadioSetupDialog::vkampVariantChanged, this, [this]() {
        const int saved = PeripheralSettings::deviceInt(
            "Vkamp", "Variant", static_cast<int>(Vkamp::Variant::W2000));
        m_appletPanel->vkampApplet()->setVariant(static_cast<Vkamp::Variant>(saved));
    });
    // Toggle of SliceLetterDisplay → repaint every slice-letter widget
    // by re-emitting letterChanged on each slice (#2606).
    connect(dlg, &RadioSetupDialog::sliceLetterDisplayModeChanged,
            this, [this]() {
        for (auto* s : m_radioModel.slices())
            s->emitLetterRefresh();
    });
    connect(dlg, &QDialog::finished, this, [this, prevComp]() {
#ifdef HAVE_SERIALPORT
        // Re-load serial port settings if changed (on worker thread)
        QMetaObject::invokeMethod(m_serialPort, [this] { m_serialPort->loadSettings(); });
        // Re-check FlexControl open/close state
        auto& fcs = AppSettings::instance();
        bool fcOpen = fcs.value("FlexControlOpen", "False").toString() == "True";
        QString fcPort = fcs.value("FlexControlPort").toString();
        bool fcInvert = fcs.value("FlexControlInvertDir", "False").toString() == "True";
        QMetaObject::invokeMethod(m_flexControl, [this, fcOpen, fcPort, fcInvert] {
            // Unconditional close() — see the matching comment on the
            // serialSettingsChanged path above. (#4574)
            if (fcOpen) {
                if (fcPort.isEmpty()) {
                    m_flexControl->close();
                } else if (!m_flexControl->isOpen() || m_flexControl->portName() != fcPort) {
                    m_flexControl->close();
                    m_flexControl->open(fcPort);
                }
            } else {
                m_flexControl->close();
            }
            m_flexControl->setInvertDirection(fcInvert);
        });
#endif
        // Re-evaluate CW decode panel and TX tap from the dialog's
        // RX/TX toggles, plus run state vs current slice mode (#2417).
        refreshCwDecodeState();
        // Same for the Phone & CW page's RTTY Decode toggle — this is how the
        // pane comes back after the operator dismissed it with ✕ (#5353).
        refreshRttyDecodeState();

        // If audio compression changed, recreate the RX audio stream
        QString newComp = m_radioModel.audioCompressionParam();
        if (newComp != prevComp && m_radioModel.isConnected()) {
            qDebug() << "MainWindow: audio compression changed from" << prevComp
                     << "to" << newComp << "— recreating audio stream";
            m_radioModel.removeRxAudioStream();
            QTimer::singleShot(500, this, [this]() {
                m_radioModel.createRxAudioStream();
            });
            updateNr2Availability();  // Disable NR2 if switching to Opus (#1597)
        }
    });
}

// wireAetherDspWidget() lives in MainWindow_Wiring.cpp (#3351 Phase 1d).
void MainWindow::paintEvent(QPaintEvent* event)
{
    QPainter p(this);
    const QColor bg = ThemeManager::instance().color("color.background.app");
    p.setCompositionMode(QPainter::CompositionMode_Source);

    p.fillRect(rect(), bg.isValid() ? bg : QColor("#0f0f1a"));
    QMainWindow::paintEvent(event);
}

#ifdef Q_OS_WIN
void MainWindow::applyWindowsCaptionStyles()
{
    // Those hints are also what gave the HWND its minimize/maximize boxes,
    // which taskbar-click minimize, Win+Up and snap-to-maximize all need.
    if (!windowFlags().testFlag(Qt::ExpandedClientAreaHint)) {
        return;
    }
    HWND hwnd = reinterpret_cast<HWND>(winId());
    if (!hwnd) {
        return;
    }
    const LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
    const LONG_PTR desired = style | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    // On Windows 10 this frame change is also what routes WM_NCCALCSIZE
    // through nativeEvent() before setFramelessWindow() and the startup
    // re-apply measure the client rect; Qt answered it at creation.
    if (style != desired) {
        SetWindowLongPtr(hwnd, GWL_STYLE, desired);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER
                     | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
}

QRect MainWindow::nativeClientRect() const
{
    HWND hwnd = reinterpret_cast<HWND>(winId());
    RECT client{};
    if (!hwnd || !GetClientRect(hwnd, &client)) {
        return {};
    }
    POINT origin{0, 0};
    ClientToScreen(hwnd, &origin);
    return QRect(origin.x, origin.y, client.right - client.left, client.bottom - client.top);
}

void MainWindow::setNativeClientRect(const QRect& client)
{
    HWND hwnd = reinterpret_cast<HWND>(winId());
    RECT window{};
    const QRect clientNow = nativeClientRect();
    if (!hwnd || !client.isValid() || !clientNow.isValid() || !GetWindowRect(hwnd, &window)) {
        return;
    }
    const QRect windowNow(window.left, window.top,
                          window.right - window.left, window.bottom - window.top);
    const QRect target = WindowChrome::windowRectForClient(client, windowNow, clientNow);
    SetWindowPos(hwnd, nullptr, target.x(), target.y(), target.width(), target.height(),
                 SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE);
}

bool MainWindow::nativeClientRectRestorable() const
{
    return isVisible() && windowFlags().testFlag(Qt::ExpandedClientAreaHint)
        && !(windowState() & (Qt::WindowMinimized | Qt::WindowMaximized | Qt::WindowFullScreen));
}

void MainWindow::saveNativeClientRect(const QString& role)
{
    auto& s = AppSettings::instance();
    QJsonObject doc = QJsonDocument::fromJson(
        s.value(WindowChrome::kNativeGeometryKey).toString().toUtf8()).object();
    const QRect client = nativeClientRectRestorable() ? nativeClientRect() : QRect();
    if (client.isValid()) {
        doc = WindowChrome::withNativeClientRect(doc, role, client, devicePixelRatioF());
    } else {
        doc.remove(role);
    }
    s.setValue(WindowChrome::kNativeGeometryKey,
               QString::fromUtf8(QJsonDocument(doc).toJson(QJsonDocument::Compact)));
}

void MainWindow::restoreNativeClientRect(const QString& role)
{
    if (!nativeClientRectRestorable()) {
        return;
    }
    const QJsonObject doc = QJsonDocument::fromJson(
        AppSettings::instance().value(WindowChrome::kNativeGeometryKey).toString().toUtf8())
        .object();
    const QRect saved = WindowChrome::savedNativeClientRect(doc, role, devicePixelRatioF());
    if (saved.isValid()) {
        setNativeClientRect(saved);
    }
}

void MainWindow::applyWindowsFrameColor()
{
    // DWMWA_BORDER_COLOR exists from Windows 11 (build 22000). Windows 10 has
    // no visible border once nativeEvent makes the whole window client area.
    constexpr DWORD kDwmBorderColor = 34;
    if (QOperatingSystemVersion::current() < QOperatingSystemVersion::Windows11
        || !windowHandle()) {
        return;
    }
    const QColor bg = ThemeManager::instance().color("color.background.app");
    if (!bg.isValid()) {
        return;
    }
    const COLORREF border = RGB(bg.red(), bg.green(), bg.blue());
    DwmSetWindowAttribute(reinterpret_cast<HWND>(winId()), kDwmBorderColor,
                          &border, sizeof(border));
}

static LRESULT frameHitCode(WindowChrome::FrameHit hit)
{
    switch (hit) {
    case WindowChrome::FrameHit::Left:        return HTLEFT;
    case WindowChrome::FrameHit::Right:       return HTRIGHT;
    case WindowChrome::FrameHit::Top:         return HTTOP;
    case WindowChrome::FrameHit::Bottom:      return HTBOTTOM;
    case WindowChrome::FrameHit::TopLeft:     return HTTOPLEFT;
    case WindowChrome::FrameHit::TopRight:    return HTTOPRIGHT;
    case WindowChrome::FrameHit::BottomLeft:  return HTBOTTOMLEFT;
    case WindowChrome::FrameHit::BottomRight: return HTBOTTOMRIGHT;
    case WindowChrome::FrameHit::Client:      break;
    }
    return HTCLIENT;
}

bool MainWindow::nativeEvent(const QByteArray& eventType, void* message, qintptr* result)
{
    auto* msg = static_cast<MSG*>(message);
    // Under the expanded client area Qt 6.12 answers WM_NCHITTEST by turning
    // the live mouse-button state into synthetic presses, which doubles real
    // clicks and closes menus as they open (#6272). Answer it here instead:
    // the resize band at the edges, client area everywhere else.
    if (msg && result && msg->message == WM_NCHITTEST
        && windowFlags().testFlag(Qt::ExpandedClientAreaHint)) {
        RECT window{};
        GetWindowRect(msg->hwnd, &window);
        int borderX = 0;
        int borderY = 0;
        if (!IsZoomed(msg->hwnd) && !isFullScreen()) {
            const UINT dpi = GetDpiForWindow(msg->hwnd);
            const int padded = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            borderX = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + padded;
            borderY = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + padded;
        }
        const QPoint point(GET_X_LPARAM(msg->lParam), GET_Y_LPARAM(msg->lParam));
        const QRect rect(window.left, window.top,
                         window.right - window.left, window.bottom - window.top);
        *result = frameHitCode(WindowChrome::expandedFrameHit(point, rect, borderX, borderY));
        return true;
    }
    // ANAN fork build 625 (operator, 22.11: "the top part of the main
    // window's top panel blinks, as if a white canvas showed under it, when
    // AetherRX / AetherTX opens"). Opening a window deactivates this one, and
    // WM_NCACTIVATE's default handling repaints the non-client caption strip
    // for the new active/inactive state -- under the expanded client area
    // that strip is where the top panel is drawn, so Windows' caption colour
    // flashed over it until Qt painted again. Let Windows update the state but
    // not paint: lParam -1 tells DefWindowProc to skip the non-client repaint.
    if (msg && result && msg->message == WM_NCACTIVATE
        && windowFlags().testFlag(Qt::ExpandedClientAreaHint)) {
        *result = DefWindowProc(msg->hwnd, WM_NCACTIVATE, msg->wParam, -1);
        return true;
    }
    // ANAN fork build 705 (operator, 25.11: the 1-pixel stripe -- a missing
    // column -- that hid the + of the rate button). Windows 11, normal state:
    // Qt's own answer left the native client area 8 px in from the window on
    // the left, right and bottom (ResizeDiag of build 698: GetClientRect 1621
    // of a 1637 window), while Qt takes the window's frame from the style
    // (QWindowsGeometryHint::frame -> AdjustWindowRectExForDpi: 5 px) and
    // draws the window 1627 wide; the blit swap chain (build 461) is
    // stretched by Windows onto the 1621 client area, dropping 6 columns.
    // Claiming the whole window as client (build 699) or the flip model made
    // the window shake while its edge was dragged. Here the client area is
    // inset by exactly the frame Qt counts with -- AdjustWindowRectExForDpi
    // of the window's own style and DPI, left / right / bottom; the top stays
    // the window's top, as under Qt's expanded client area -- so Windows and
    // Qt agree on the size and nothing is stretched. Maximized and full
    // screen keep Qt's answer. (Build 706: the insets are now Qt's own, see
    // below.)
    if (msg && result && msg->message == WM_NCCALCSIZE && msg->wParam
        && windowFlags().testFlag(Qt::ExpandedClientAreaHint)
        && !WindowChrome::claimsWholeWindowAsClient(windowFlags(),
                                                    QOperatingSystemVersion::current())
        && !IsZoomed(msg->hwnd) && !isFullScreen()) {
        // Build 706: AdjustWindowRectExForDpi gave 7 px here (ResizeDiag of
        // build 705: client 1300 of a 1314 window) while Qt still counted 5
        // (QWindow 1304) -- Qt's margins are not that call. So the insets are
        // taken from Qt itself: where Qt has the client (QWindow::geometry())
        // inside the window rectangle it is being resized from (rgrc[1], the
        // old window rect, which that geometry belongs to). Taken only when
        // they are plausible (0..32 px, the geometry inside the rectangle);
        // otherwise (first creation, ...) Qt answers as before.
        auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(msg->lParam);
        const QRect qtClient = windowHandle() ? windowHandle()->geometry() : QRect();
        const RECT& oldWindow = params->rgrc[1];
        const int insetLeft = qtClient.left() - oldWindow.left;
        const int insetRight = oldWindow.right - (qtClient.right() + 1);
        const int insetTop = qtClient.top() - oldWindow.top;
        const int insetBottom = oldWindow.bottom - (qtClient.bottom() + 1);
        auto plausible = [](int v) { return v >= 0 && v <= 32; };
        if (qtClient.isValid() && plausible(insetLeft) && plausible(insetRight)
            && plausible(insetTop) && plausible(insetBottom)) {
            // Build 709 (operator, 25.11: "now a white strip at the top, of
            // uneven width, the first quarter wider -- the canvas shows"). An
            // inset at the top is non-client area Windows paints itself (the
            // light caption strip); the expanded client area must reach the
            // window's top. The top stays at the window's top and Qt's top
            // inset is added to the bottom one, so the client area keeps Qt's
            // height (nothing stretched vertically either).
            // Build 710 (operator: "now the strip is at the bottom"). FrameDiag
            // of 709: window 987 high, client 973 (top 0, bottom 14 -- 9 + 5),
            // Qt's client at +5,+9: Qt's own margins are 5 left / right /
            // bottom, and it takes the top as (window - client height) minus
            // its bottom (QWindowsWindow::calculateFullFrameMargins, the
            // "typical frame" rule). The 9 at the top was only that rule fed
            // back from our own earlier answer; the 14 at the bottom showed
            // past the invisible resize border. Bottom = Qt's bottom alone and
            // top 0: then Qt's rule gives a top of 0 itself, its client equals
            // Windows' (+5,+0) in place and size, and the bottom stays inside
            // the invisible border.
            RECT& client = params->rgrc[0];
            client.left += insetLeft;
            client.right -= insetRight;
            client.bottom -= insetBottom;
            *result = 0;
            return true;
        }
    }
    // The whole window is client area, inset only while maximized so nothing
    // sits past the screen edge; the WM_NCHITTEST above keeps the edges resizable.
    if (msg && result && msg->message == WM_NCCALCSIZE && msg->wParam
        && WindowChrome::claimsWholeWindowAsClient(windowFlags(),
                                                   QOperatingSystemVersion::current())) {
        if (IsZoomed(msg->hwnd) && !isFullScreen()) {
            const UINT dpi = GetDpiForWindow(msg->hwnd);
            const int padded = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            const int borderX = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + padded;
            const int borderY = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + padded;
            RECT& client = reinterpret_cast<NCCALCSIZE_PARAMS*>(msg->lParam)->rgrc[0];
            client.left += borderX;
            client.top += borderY;
            client.right -= borderX;
            client.bottom -= borderY;
        }
        *result = 0;
        return true;
    }
    return QMainWindow::nativeEvent(eventType, message, result);
}
#endif

void MainWindow::showEvent(QShowEvent* event)
{
    QMainWindow::showEvent(event);
#ifdef Q_OS_MACOS
    mac::updateNativeTitleVisibility(this);
#endif
#ifdef Q_OS_WIN
    // Every show: setWindowFlags() (View -> Frameless Window) re-creates the
    // native window with Qt's own style set.
    applyWindowsCaptionStyles();
    applyWindowsFrameColor();
#endif

    // AetherTX left open last session. toggleAetherialStrip() lazy-creates and
    // shows. Before a session connects the route is unknown, so restore is
    // allowed; a later capability/mic update hides the editor silently if its
    // route is blocked.
    if (m_restoreAetherRxOnShow) {
        m_restoreAetherRxOnShow = false;
        QTimer::singleShot(0, this, [this]() {
            if (!windowIsShowing(m_rxDialog))
                ensureAetherRxDialog();
        });
    }
    if (m_restoreAetherialStripOnShow) {
        m_restoreAetherialStripOnShow = false;
        QTimer::singleShot(0, this, [this]() {
            if (windowIsShowing(m_aetherialStrip)) return;
            if (txAudioPathBlock() == TxAudioPathBlock::None) {
                toggleAetherialStrip();
            } else {
                // Restore is automatic, not an operator attempt to open
                // AetherTX. Leave the applet's callout to explain the route
                // without a modal.
                auto& s = AppSettings::instance();
                s.setValue("AetherialStripVisible", "False");
                s.save();
            }
        });
    }

    // The caption controls are keyboard-reachable, which puts them first in the
    // window's tab order — so Qt hands them the initial focus and the window
    // opens with a focus ring drawn around a traffic light.  Drop it: a freshly
    // opened window should show no focus ring until the operator tabs or
    // clicks.  They stay fully reachable by Tab, which is what the a11y
    // contract actually requires.
    QTimer::singleShot(0, this, [this]() {
        auto* caption = m_titleBar ? m_titleBar->captionButtons() : nullptr;
        QWidget* focused = QApplication::focusWidget();
        if (caption && focused && caption->isAncestorOf(focused)) {
            focused->clearFocus();
        }
    });

    if (m_startupGeometryReapplied || m_startupGeometryForFirstShow.isEmpty()) {
        return;
    }

    m_startupGeometryReapplied = true;
    // Defer to a singleShot(0) so the re-apply runs after the constructor has
    // fully returned.  This matters for the minimal-mode path: even though
    // toggleMinimalMode(true) can emit a showEvent mid-construction (via
    // showNormal()), the timer fires only once control unwinds back to the
    // event loop — by which point m_startupGeometryForFirstShow has been
    // finalized (swapped to the MinimalModeGeometry blob when present), so the
    // correct blob is the one that gets re-applied. (#3319)
    QTimer::singleShot(0, this, &MainWindow::reapplyStartupGeometryAfterShow);

    // ANAN fork, build 449: whether this program's radio session was open
    // (streaming) when it last stopped. A crash or a kill leaves it "True", and
    // only then may the start-up auto-connect take over a busy radio as this
    // program's own leftover session; after a normal exit a busy radio belongs
    // to another program (the original AetherSDR, Thetis, ...) and is left alone.
    connect(&m_radioModel, &RadioModel::connectionStateChanged, this, [](bool on) {
        auto& st = AppSettings::instance();
        st.setValue("RadioSessionOpen", on ? "True" : "False");
        st.save();
    });

    // ANAN fork, build 446: MicronSDR's modules and cty.dat are separate files;
    // a user who copied only the program, ran it from inside the ZIP, or whose
    // antivirus removed a module got only "not loaded" deep in the FTX panel.
    // Once after start, list what is missing and where it should be; the user
    // can silence the warning for exactly that set of files.
    QTimer::singleShot(1500, this, [this]() {
        // Build 537: what is there, in every log (size, download mark).
        qCInfo(lcGui).noquote() << "Module files in"
                                << QDir::toNativeSeparators(ModuleFiles::libDir()) << "--"
                                << ModuleFiles::inventory().join(QStringLiteral("; "));
        // ANAN fork build 539 (operator, 20.11: the Windows 11 user says the
        // FTX mode "was not there" until he replaced the module files; his
        // log has no attempt to start it, so it shows nothing). The FTX
        // modules are loaded once here, off the GUI thread -- only to write
        // into every log whether the system lets them load, and its own
        // words if it does not.
        {
            // Build 1133: libftx 1.30 (OpenMP) -- libgomp reads the stack of
            // its threads when the library loads, and this test is the first
            // load: the same OMP_STACKSIZE as FtUnit::load() sets (build
            // 1143: also in msvcrt's environment, which libgomp reads).
            ModuleFiles::prepareOpenMpStack();
            const QString dir = ModuleFiles::libDir();
            const QStringList probes{ModuleFiles::fileName(QStringLiteral("libftx")),
                                     ModuleFiles::fileName(QStringLiteral("libjs8"))};
            std::thread([dir, probes] {
                for (const QString& file : probes) {
                    const QString path = QDir(dir).filePath(file);
                    if (!QFileInfo::exists(path))
                        continue;   // reported as missing below
                    QLibrary lib(path);
                    if (lib.load()) {
                        // Left loaded (the mode loads it anyway; unloading a
                        // module with its own runtime is the riskier thing).
                        qCInfo(lcGui).noquote() << "Module load test:" << file << "loads";
                    } else {
                        qCWarning(lcGui).noquote()
                            << "Module load test:" << file << "is there but does NOT load --"
                            << lib.errorString()
                            << (ModuleFiles::downloadMark(path).isEmpty()
                                    ? QString()
                                    : QStringLiteral("(the file is marked as downloaded)"));
                    }
                }
            }).detach();
        }
        const QList<ModuleFiles::Entry> gone = ModuleFiles::missing();
        if (gone.isEmpty())
            return;
        QStringList lines, names;
        for (const auto& e : gone) {
            lines << QStringLiteral("%1  (%2) - %3")
                         .arg(e.file, e.feature, QDir::toNativeSeparators(e.dir));
            names << e.file;
        }
        qCWarning(lcGui).noquote() << "Module files missing:" << names.join(QStringLiteral(", "))
                                   << "in" << QDir::toNativeSeparators(ModuleFiles::libDir());
        auto& st = AppSettings::instance();
        const QString key = QStringLiteral("ModuleFilesWarningDismissed");
        if (st.value(key).toString() == names.join(QLatin1Char(',')))
            return;
        QMessageBox box(QMessageBox::Warning, QStringLiteral("AetherSDR - files missing"),
                        QStringLiteral("These files were not found, so the modes that need them "
                                       "will not work:\n\n%1\n\n%2")
                            .arg(lines.join(QLatin1Char('\n')), ModuleFiles::missingAdvice()),
                        QMessageBox::Ok, this);
        auto* dontShow = new QCheckBox(QStringLiteral("Do not warn again about these files"), &box);
        box.setCheckBox(dontShow);
        box.exec();
        if (dontShow->isChecked()) {
            st.setValue(key, names.join(QLatin1Char(',')));
            st.save();
        }
    });
}

void MainWindow::reapplyStartupGeometryAfterShow()
{
    if (m_startupGeometryForFirstShow.isEmpty()) {
        return;
    }

    // Pop-out applet containers are restored and shown during construction.
    // Re-apply the main-window geometry after this window is mapped so Qt
    // honors the saved monitor instead of the last pop-out's screen. (#3319)
    restoreGeometry(m_startupGeometryForFirstShow);
#ifdef Q_OS_WIN
    // Qt 6.12's frame margins under the expanded client area do not match the
    // window, so neither restoreGeometry() nor geometry() round-trips its size.
    // Put back the client rect Windows reported at exit, if the scale matches.
    restoreNativeClientRect(QStringLiteral("main"));
#endif

    // Test the frame's center against each screen's full geometry rather than
    // the top-left against availableGeometry().  A top-left landing in a
    // taskbar/panel exclusion strip (or in a gap between two displays whose
    // union covers the center) would otherwise be misreported as off-screen;
    // the center on full geometry matches "is this window on a real display".
    bool onScreen = false;
    const QPoint center = frameGeometry().center();
    for (QScreen* screen : QGuiApplication::screens()) {
        if (screen && screen->geometry().contains(center)) {
            onScreen = true;
            break;
        }
    }
    if (onScreen) {
        return;
    }

    // Clamp to a connected screen if the saved monitor was removed.
    if (QScreen* screen = QGuiApplication::primaryScreen()) {
        const QRect available = screen->availableGeometry();
        move(available.center().x() - width() / 2,
             available.center().y() - height() / 2);
    }
}

void MainWindow::resizeEvent(QResizeEvent* event)
{
    QMainWindow::resizeEvent(event);
    // Anchor the frameless-mode size grip to the bottom-right corner,
    // overlaying the status bar.  Direct child of MainWindow so the
    // grip's native dotted-texture paint isn't suppressed by the
    // status-bar stylesheet.
    if (m_sizeGrip) {
        const int s = m_sizeGrip->width();
        m_sizeGrip->move(width() - s - 1, height() - s - 1);
        m_sizeGrip->raise();
    }
}

void MainWindow::updateStatusBarMinimumWidth()
{
    if (m_minimalMode || !m_statusBarContainer || statusBar()->isHidden()
        || !statusBar()->currentMessage().isEmpty()) {
        return;
    }

    if (QLayout* layout = m_statusBarContainer->layout()) {
        layout->activate();
    }
    m_statusBarContainer->updateGeometry();
    statusBar()->updateGeometry();

    const int sizeGripAllowance =
        (m_sizeGrip && m_sizeGrip->isVisible()) ? m_sizeGrip->width() + 4 : 4;
    // Build 832: and never narrower than the bar on which the elements fit
    // around the centred station name (layoutBottomCenter).
    const int statusMinWidth =
        std::max(m_statusBarContainer->minimumSizeHint().width(), m_bottomMinWidth)
        + sizeGripAllowance;
    const int screenWidthCap =
        screen() ? screen()->availableGeometry().width() : statusMinWidth;
    const int boundedMinWidth =
        qBound(1024, statusMinWidth, qMax(1024, screenWidthCap));
    setMinimumSize(boundedMinWidth, qMax(400, minimumHeight()));
}

// ANAN fork build 953 (operator, 1.12: "with Show Applets when minimized on,
// Minimize in the right-click menu minimizes the popped-out applets too --
// yet it is the same as the window's minimize button"). OUR ERROR: the menu
// item minimized the main window from inside the popped-out panadapter's menu
// (another window active), and the hand-over done afterwards, on the state
// change, did not bring the applets back. Now the menu calls this, after the
// menu has closed: the applets are handed over BEFORE the main window
// minimizes, so Windows never hides them; the state change then finds them
// handed over already.
void MainWindow::minimizeKeepingApplets()
{
    handOffFloatingApplets();
    showMinimized();
}

void MainWindow::handOffFloatingApplets()
{
#ifdef Q_OS_WIN
    {
        if (AppSettings::instance().value(QStringLiteral("ShowAppletsWhenMinimized"), QStringLiteral("False"))
                .toString() != QLatin1String("True"))
            return;
        if (!m_minimizedAppletOwner) {
            m_minimizedAppletOwner = new QWindow;   // never shown: an owner that is not minimized
            m_minimizedAppletOwner->create();
        }
        // WId is an integer (quintptr) on Windows: static_cast, not reinterpret_cast.
        const auto owner = static_cast<LONG_PTR>(m_minimizedAppletOwner->winId());
        const QWidgetList tops = QApplication::topLevelWidgets();
        for (QWidget* w : tops) {
            // Build 1057: the detached applet panel too (owned since 1057).
            if (!w || !w->isVisible()
                || !(w->inherits("AetherSDR::FloatingContainerWindow") || w == m_appletPanelFloatWindow)
                || !w->windowHandle())
                continue;
            const HWND h = reinterpret_cast<HWND>(w->winId());
            const LONG_PTR before = GetWindowLongPtr(h, GWLP_HWNDPARENT);
            if (before == owner)
                continue;
            m_appletsKeptOnMinimize.append({QPointer<QWidget>(w), static_cast<quintptr>(before)});
            SetWindowLongPtr(h, GWLP_HWNDPARENT, owner);
            // Windows may have hidden it with the main window already: back
            // on screen, not activated.
            ShowWindow(h, SW_SHOWNOACTIVATE);
        }
    }
#endif
}

void MainWindow::keepFloatingAppletsOnMinimize()
{
#ifdef Q_OS_WIN
    if (windowState().testFlag(Qt::WindowMinimized)) {
        handOffFloatingApplets();   // build 953: the hand-over moved there
        return;
    }
    if (m_appletsKeptOnMinimize.isEmpty())
        return;
    for (const auto& kept : m_appletsKeptOnMinimize) {
        if (kept.first && kept.first->windowHandle())
            SetWindowLongPtr(reinterpret_cast<HWND>(kept.first->winId()), GWLP_HWNDPARENT,
                             static_cast<LONG_PTR>(kept.second));
    }
    m_appletsKeptOnMinimize.clear();
#endif
}

void MainWindow::changeEvent(QEvent* event)
{
    QMainWindow::changeEvent(event);

    // Build 948: popped-out applets stay on screen while minimized (option).
    if (event->type() == QEvent::WindowStateChange)
        keepFloatingAppletsOnMinimize();

    // Principle VI fail-safe (#3888): if a momentary keying key (PTT-hold, CW
    // straight key / paddles) is held when the window is deactivated, its
    // KeyRelease is delivered to whatever now has focus and never reaches our
    // event filter — the flag would stay set and TX would stay keyed. Force the
    // whole family back to RX on deactivation. (Belt-and-suspenders for the
    // app-backgrounded case lives in eventFilter via ApplicationStateChange.)
    if (event->type() == QEvent::ActivationChange && !isActiveWindow()) {
        failSafeMomentaryKeyingToRx("window-deactivate");
        // A held Monitor TX key loses its KeyRelease exactly the same way, and
        // would leave the split's audio rearranged with nothing to release.
        // (A FlexControl/HID toggle has no release to lose; it stays on.)
        if (m_splitMonitorKeyHeld)
            endSplitMonitor();
    }

    // A dialog does not follow its parent into a macOS full-screen Space
    // (#5788): Qt's NSPanel MoveToActiveSpace only moves on order-front. Qt
    // delivers WindowStateChange after windowDidEnterFullScreen, so one re-show
    // via showConnectionDialog() lands it on the new Space with no delay. Not
    // Qt::Tool (needs WA_MacAlwaysShowToolWindow, changes taskbar behaviour, may
    // not sit above a parented Qt::Dialog). Not platform-guarded: the re-show is
    // harmless elsewhere.
    if (event->type() == QEvent::WindowStateChange) {
        const auto* wse = static_cast<QWindowStateChangeEvent*>(event);
        const bool wasFull = wse->oldState().testFlag(Qt::WindowFullScreen);
        const bool nowFull = windowState().testFlag(Qt::WindowFullScreen);
        if (wasFull != nowFull && m_connPanel && m_connPanel->isVisible())
            showConnectionDialog();
    }

    if (event->type() != QEvent::WindowStateChange
        || !m_minimalMode
        || m_exitingMinimalMode
        || m_enteringMinimalMode) {
        return;
    }

    const Qt::WindowStates state = windowState();
    if (!(state & (Qt::WindowMaximized | Qt::WindowFullScreen)))
        return;

    // WM/keyboard/double-click maximized us while in minimal mode.  Defer
    // the exit so we don't tear down geometry mid-event-dispatch; the
    // re-entry guard prevents a second changeEvent (from showNormal inside
    // toggleMinimalMode) from re-scheduling.
    m_exitingMinimalMode = true;
    QTimer::singleShot(0, this, [this]() {
        if (m_minimalMode)
            toggleMinimalMode(false);
        m_exitingMinimalMode = false;
    });
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    // ANAN fork build 1242: AetherRX / AetherTX open at exit reopen at the
    // next start (read in the constructor); taken first, before any window
    // goes down with this one.
    {
        auto& st = AppSettings::instance();
        st.setValue(QStringLiteral("AnanAetherRxOpen"),
                    windowIsShowing(m_rxDialog) ? QStringLiteral("True") : QStringLiteral("False"));
        st.setValue(QStringLiteral("AnanAetherTxOpen"),
                    windowIsShowing(m_aetherialStrip) ? QStringLiteral("True") : QStringLiteral("False"));
        st.save();
    }
    // Build 388: leave the FTX mode FIRST, so that what is saved below is the
    // receiver as it was before the mode. Log 20261114-151751: the program
    // had been closed in FTX and came up with RX1 in "DIGU, 100 .. 4000 Hz"
    // as its ordinary state -- "receiver 1 gives no sound in normal mode".
    deactivateFtx();
    m_pendingDisplayWrites.flush();
    // Build 227: the band the program closes on is remembered as it is.
    ananBandMemFlush();
    ananSessionCaptureAll();   // build 544: every receiver as the program closes
    ShutdownTrace closeEventTrace("main_window.close_event");
#ifdef Q_OS_MACOS
    // Shared Ulanzi access temporarily remaps only the dial's system key
    // events. Restore that mapping while the macOS HID event system and Qt
    // event loop are still live; ~MainWindow runs only after app.exec().
    if (m_dialBackend) {
        ShutdownTrace trace("controllers.dial.stop");
        m_dialBackend->stop();
    }
#endif
    // Release the TGXL/PGXL native control sockets explicitly so the radio
    // can resume polling them on behalf of other clients (e.g. Maestro).
    // The radio-disconnect handler does this via a queued connection on
    // RadioModel::connectionStateChanged(false), but closeEvent does not
    // pump the event loop before QMainWindow::closeEvent() returns — so
    // without an explicit call the QTcpSockets are destroyed implicitly
    // during MainWindow tear-down, leaving the TGXL's single control slot
    // in a half-open state and producing the flickering Tun/SWR meters
    // reported on Maestro (#3079).
    m_tgxlConn.disconnect();
    m_pgxlConn.disconnect();
    // Same reasoning applies to the VK3AMP peripheral -- it has no
    // radio-disconnect handler to ride at all (design doc's own "zero radio
    // awareness" -- it never learns the app is closing otherwise), so
    // without this the amp's TCP control socket is torn down implicitly by
    // ~VkampConnection() as MainWindow's members are destructed, well after
    // this function returns, leaving the amp holding a stale half-open
    // connection instead of seeing a clean close.
    m_vkampConn.disconnect();
    // The KPA1500 is in exactly the same position: zero radio awareness, so
    // it never learns the app is closing. Closing it here also gives its
    // destructor-path unkey somewhere to run while the event loop is still
    // live, rather than during member destruction (#4097).
    m_kpa1500Conn.disconnect();
    // The RF-KIT likewise has zero radio awareness. Closing it here also aborts
    // any request still in flight while the event loop is live, rather than
    // leaving that to member destruction.
    m_rfkitConn.disconnect();
    // The LP-100A is likewise independent of the radio lifecycle and may be
    // connected through a shared ser2net proxy. Close it explicitly while
    // the event loop is still live instead of relying on member destruction.
    m_lpMeterConn.disconnect();
    // The CTR2 proxy's sockets likewise close while the event loop is live.
    if (m_ctr2ProxyModel) {
        m_ctr2ProxyModel->stop();
    }

    // Same event-loop reasoning: the operating-state capture flush normally
    // rides the queued backend disconnected() signal, which never lands
    // during close (two queued hops through the HL2 I/O thread). Flush
    // explicitly while the scope still resolves to the connected radio, so
    // the last tune/drive edit before quit is remembered (RFC #4603 PR 3;
    // PR #4619 review).
    m_radioModel.flushPendingOperatingState();
    // ANAN fork, build 449: a normal exit stops the radio's stream (run = 0),
    // so a radio busy at the next start is not this program's session.
    AppSettings::instance().setValue("RadioSessionOpen", "False");

    // Same reason as the TGXL/PGXL sockets above: the D-STAR helper is stopped
    // by the queued RadioModel::connectionStateChanged(false) handler, which
    // does not run during close (the event loop isn't pumped here). Without an
    // explicit stop, quitting while the radio is connected orphans the helper
    // subprocess — it keeps holding the ThumbDV serial port and can block the
    // next AetherSDR launch from reacquiring it.
    stopDigitalVoiceService(true);

    preparePanadapterUiForShutdown();
    auto& s = AppSettings::instance();
    // Build 464: closed in minimal mode, the main geometry is the full-mode
    // one (the next launch restores it, then enters minimal mode and keeps it
    // as FullModeGeometry; the minimal window comes from MinimalModeGeometryV2).
    const QByteArray fullModeGeom = m_minimalMode
        ? QByteArray::fromBase64(s.value("FullModeGeometry", "").toByteArray())
        : QByteArray();
    s.setValue("MainWindowGeometry", !fullModeGeom.isEmpty()
                                         ? fullModeGeom.toBase64()
                                         : saveGeometry().toBase64());
    s.setValue("MainWindowState",   saveState().toBase64());
#ifdef Q_OS_WIN
    // Read back on the next launch by reapplyStartupGeometryAfterShow(). A
    // maximized close keeps the last normal rect rather than erasing it.
    if (nativeClientRectRestorable() && !m_minimalMode) {
        saveNativeClientRect(QStringLiteral("main"));
    }
#endif

    // Refresh MinimalModeGeometry on close so a user who launches in
    // Minimal Mode, drags the window, and quits without ever toggling
    // back to full mode still gets their position restored next launch.
    // Without this, MinimalModeGeometry is only written by
    // toggleMinimalMode(false) and stays stale — visible as a position
    // drift each launch, most pronounced with FramelessWindowHint on
    // Windows where the WM no longer caches pos() for us.  Skip when
    // maximized/fullscreen to match the abnormal-state guard in
    // toggleMinimalMode(false). (#2483)
    if (m_minimalMode &&
        !(windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen))) {
        s.setValue("MinimalModeGeometryV2", saveGeometry().toBase64());   // build 464
#ifdef Q_OS_WIN
        saveNativeClientRect(QStringLiteral("minimalModeV2"));
#endif
    }

    // Close the applet-panel pop-out window if it's floating.  We
    // must do this explicitly because the window has parent=nullptr
    // (Qt::Window, top-level) so Qt won't auto-close it when the
    // main window exits.  m_shuttingDown gates the eventFilter so
    // AppletPanelFloating stays True for restart persistence.
    if (m_appletPanelFloatWindow) {
        m_appletPanelFloatWindow->close();
    }
    // AetherMap is an independent window that Qt will not close either. Close
    // it here, while the radio is still connected and RadioModel alive, so its
    // done() cancels an armed or transmitting WSPR beacon and stops its
    // clients. Otherwise only its destructor would, after ~MainWindow has
    // already destroyed the RadioModel the beacon's PTT-off goes through.
    if (m_pskReporterMapDialog && m_pskReporterMapDialog->isVisible()) {
        m_pskReporterMapDialog->reject();
    }
    // SplitterState no longer saved (2-pane layout uses stretch factors)
    // ConnPanelCollapsed removed — panel is now a popup dialog

    s.setValue("MemoryDialogOpen",
        (m_memoryDialog && m_memoryDialog->isVisible()) ? "True" : "False");

    // Save active slice frequency/mode so the next empty-radio reconnect can
    // recreate a default slice at a sensible place (see RadioModel slice-list
    // handling). NOT used for panadapter centering — the radio is
    // authoritative for that (#1493).
    auto* sl = activeSlice();
    if (sl) {
        s.setValue("LastFrequency", QString::number(sl->frequency(), 'f', 6));
        s.setValue("LastMode", sl->mode());
    }

    // Save per-slice DAX channel assignments for restore on next launch.
    // Keyed by slice index (A=0, B=1, ...) since radio-assigned IDs change.
    {
        const QList<SliceModel*> slices = m_radioModel.slices();
        for (int i = 0; i < slices.size(); ++i) {
            const QString key = DaxRestorePolicy::keyForIndex(i);
            if (slices[i]->daxChannel() > 0) {
                s.setValue(key, QString::number(slices[i]->daxChannel()));
            } else {
                s.remove(key);
            }
        }
        // #4558: also drop keys beyond the slice count at quit, so a config
        // poisoned by an earlier multi-slice quit self-heals instead of staying
        // armed forever. Both preconditions — connected AND holding a populated
        // slice list — are load-bearing; DaxRestorePolicy::staleKeysToPrune()
        // carries why, and the unit test pins both.
        for (const QString& key :
             DaxRestorePolicy::staleKeysToPrune(m_radioModel.isConnected(),
                                                slices.size())) {
            s.remove(key);
        }
    }

    // DAX IQ channel is radio-authoritative — no client-side persistence needed.
    // The radio echoes daxiq_channel in pan status on reconnect.

    // Persist an automatically-disabled method as enabled so quitting while an
    // audible CW/digital slice is present does not erase the user's selection.
    // A manual button override clears the remembered method, so actual visible
    // state remains authoritative in that case.
    // ANAN fork build 591: NR2 / NNR / DFNR are kept per receiver
    // (AnanRxDspStore); what is kept here is the post-processing method.
    const QString persistedAetherDspMethod =
        m_aetherDspModePolicy.methodForPersistence(ananPostProcessingMethod());
    Nr2SettingsModel::instance().setEnabled(
        persistedAetherDspMethod == QStringLiteral("NR2"));
    s.setValue("ClientRn2Enabled",
               persistedAetherDspMethod == QStringLiteral("RN2") ? "True" : "False");
    s.setValue("ClientNr4Enabled",
               persistedAetherDspMethod == QStringLiteral("NR4") ? "True" : "False");
    s.setValue("ClientDfnrEnabled",
               persistedAetherDspMethod == QStringLiteral("DFNR") ? "True" : "False");
    s.setValue("ClientMnrEnabled",
               persistedAetherDspMethod == QStringLiteral("MNR") ? "True" : "False");
    NnrSettings::setEnabled(persistedAetherDspMethod == QStringLiteral("NNR"));
    // BNR not persisted — requires manual enable each session

    s.save();

    // Suppress reconnect dialog during shutdown (#527)
    m_userDisconnected = true;
    m_wanReconnectTimer.stop();
    m_wanReconnectAttemptInProgress = false;
    if (m_reconnectDlg) {
        QDialog* reconnectDialog = m_reconnectDlg;
        m_reconnectDlg = nullptr;
        reconnectDialog->close();
        delete reconnectDialog;
    }

    m_discovery.stopListening();

#ifdef HAVE_RADE
    // Deactivate RADE before disconnecting so the mute-restore command
    // reaches the radio while the connection is still alive. Without this,
    // the destructor's deactivateRADE() runs after disconnectFromRadio()
    // has already closed the socket — audio_mute=1 is left stranded on
    // the radio and the slice appears muted on the next session.
    if (m_radeSliceId >= 0)
        deactivateRADE();
#endif

    // Stop NR2 wisdom generation from starting another plan: the disconnect
    // below can rebuild NNR on the audio thread, which waits for the planner.
    // Rejecting the dialog runs its own cancel path (flag, text, announcement).
    if (m_nr2WisdomDialog) {
        m_nr2WisdomDialog->reject();
    }
    if (m_nr2WisdomCancel) {
        m_nr2WisdomCancel->store(true);
    }
    {
        ShutdownTrace trace("radio.disconnect");
        m_radioModel.disconnectFromRadio();
    }
    audioStopRx();

    // Stop spot client worker thread
    if (m_spotThread) {
        if (m_spotThread->isRunning()) {
            DxClusterClient* dxCluster = m_dxCluster;
            DxClusterClient* rbnClient = m_rbnClient;
            WsjtxClient* wsjtxClient = m_wsjtxClient;
            SpotCollectorClient* spotCollectorClient = m_spotCollectorClient;
            PotaClient* potaClient = m_potaClient;
            EibiClient* eibiClient = m_eibiClient;
            N1MMSpotClient* n1mmSpotClient = m_n1mmSpotClient;
#ifdef HAVE_WEBSOCKETS
            FreeDvClient* freedvClient = m_freedvClient;
#endif
            {
                ShutdownTrace trace("spots.dx_cluster.disconnect");
                QMetaObject::invokeMethod(dxCluster, [dxCluster] {
                    ShutdownTrace workerTrace("spots.dx_cluster.disconnect.worker");
                    dxCluster->disconnect();
                },
                                          Qt::BlockingQueuedConnection);
            }
            {
                ShutdownTrace trace("spots.rbn.disconnect");
                QMetaObject::invokeMethod(rbnClient, [rbnClient] {
                    ShutdownTrace workerTrace("spots.rbn.disconnect.worker");
                    rbnClient->disconnect();
                },
                                          Qt::BlockingQueuedConnection);
            }
            {
                ShutdownTrace trace("spots.wsjtx.stop");
                QMetaObject::invokeMethod(wsjtxClient, [wsjtxClient] {
                    ShutdownTrace workerTrace("spots.wsjtx.stop.worker");
                    wsjtxClient->stopListening();
                },
                                          Qt::BlockingQueuedConnection);
            }
            {
                ShutdownTrace trace("spots.collector.stop");
                QMetaObject::invokeMethod(spotCollectorClient,
                                          [spotCollectorClient] {
                    ShutdownTrace workerTrace("spots.collector.stop.worker");
                    spotCollectorClient->stopListening();
                },
                                          Qt::BlockingQueuedConnection);
            }
            {
                ShutdownTrace trace("spots.pota.stop");
                QMetaObject::invokeMethod(potaClient, [potaClient] {
                    ShutdownTrace workerTrace("spots.pota.stop.worker");
                    potaClient->stopPolling();
                },
                                          Qt::BlockingQueuedConnection);
            }
            {
                ShutdownTrace trace("spots.eibi.stop");
                QMetaObject::invokeMethod(eibiClient, [eibiClient] {
                    ShutdownTrace workerTrace("spots.eibi.stop.worker");
                    eibiClient->setEnabled(false);
                },
                                          Qt::BlockingQueuedConnection);
            }
            {
                ShutdownTrace trace("spots.n1mm.stop");
                QMetaObject::invokeMethod(n1mmSpotClient,
                                          [n1mmSpotClient] {
                    ShutdownTrace workerTrace("spots.n1mm.stop.worker");
                    n1mmSpotClient->stopListening();
                },
                                          Qt::BlockingQueuedConnection);
            }
#ifdef HAVE_WEBSOCKETS
            {
                ShutdownTrace trace("spots.freedv.stop");
                QMetaObject::invokeMethod(freedvClient,
                                          [freedvClient] {
                    ShutdownTrace workerTrace("spots.freedv.stop.worker");
                    freedvClient->stopConnection();
                },
                                          Qt::BlockingQueuedConnection);
            }
#endif
            dxCluster->deleteLater();
            rbnClient->deleteLater();
            wsjtxClient->deleteLater();
            spotCollectorClient->deleteLater();
            potaClient->deleteLater();
            eibiClient->deleteLater();
            n1mmSpotClient->deleteLater();
#ifdef HAVE_WEBSOCKETS
            freedvClient->deleteLater();
#endif
            {
                ShutdownTrace trace("spots.thread.join");
                m_spotThread->quit();
                if (!m_spotThread->wait(3000))
                    trace.fail("thread_join_timeout");
            }
        } else {
            delete m_dxCluster;
            delete m_rbnClient;
            delete m_wsjtxClient;
            delete m_spotCollectorClient;
            delete m_potaClient;
            delete m_eibiClient;
            delete m_n1mmSpotClient;
#ifdef HAVE_WEBSOCKETS
            delete m_freedvClient;
#endif
        }
        m_dxCluster = nullptr;
        m_rbnClient = nullptr;
        m_wsjtxClient = nullptr;
        m_spotCollectorClient = nullptr;
        m_potaClient = nullptr;
        m_eibiClient = nullptr;
        m_n1mmSpotClient = nullptr;
#ifdef HAVE_WEBSOCKETS
        m_freedvClient = nullptr;
#endif
    }

    QMainWindow::closeEvent(event);
}

// keyPressEvent()/keyReleaseEvent() lives in MainWindow_Shortcuts.cpp (#3351 Phase 1c).
void MainWindow::cancelTransmitFromIndicator()
{
    if (!m_radioModel.isConnected()) {
        statusBar()->showMessage("TX cancel ignored: not connected", 2000);
        return;
    }

    const quint32 owner = m_radioModel.txClientHandle();
    const quint32 ours = m_radioModel.ourClientHandle();
    if (owner != 0 && ours != 0 && owner != ours
        && !m_radioModel.transmitModel().isTransmitting()) {
        statusBar()->showMessage("TX is owned by another station", 2500);
        return;
    }

    m_pttHoldActive = false;
    m_cwStraightKeyActive = false;
    m_cwLeftPaddleActive = false;
    m_cwRightPaddleActive = false;
    m_cwPaddleInputHeld = false;
    m_serialCwPaddleHeld = false;
    m_radioModel.setCwPaddleHeld(false);   // bypasses pushCwPaddleState, so reset here too (#5422)
    m_lastCwPaddleTraceId.store(0, std::memory_order_relaxed);
    m_lastCwPaddleSourceMs.store(0, std::memory_order_relaxed);

    if (m_iambicKeyer && m_iambicKeyer->isRunning()) {
        m_iambicKeyer->setPaddleState(false, false);
        m_iambicKeyer->reset();
    }
    if (m_audio)
        m_audio->setCwKeyDown(false);   // clear audible + recorder sidetone

    m_pttHoldInput = {};
    m_radioModel.cancelLocalTransmit();

    statusBar()->showMessage("TX cancel requested", 2000);
}

void MainWindow::setCwStraightKeyState(bool down, const QString& source,
                                       quint64 traceId, quint64 sourceMs)
{
    if (m_cwStraightKeyActive == down)
        return;

    m_cwStraightKeyActive = down;
    const QString actionSource = source.isEmpty()
        ? QStringLiteral("cw:straight-key")
        : source;

    if (lcCw().isDebugEnabled()) {
        const quint64 now = cwTraceNowMs();
        qCDebug(lcCw).noquote().nospace()
            << "CW action straight-key trace=" << traceId
            << " t=" << now << "ms"
            << " sinceSourceMs=" << (sourceMs ? static_cast<qint64>(now - sourceMs) : -1)
            << " source=" << actionSource
            << " down=" << down;
    }

    if (down) {
        m_cwStraightKeyInput = m_radioModel.localTxController()->capture(TxController::Activity::CwKey);
    }
    (void)m_radioModel.requestProducerCw(m_cwStraightKeyInput.request(), down, false, true, {},
                                        actionSource, traceId, sourceMs);
}

void MainWindow::setCwLeftPaddleState(bool down, const QString& source,
                                      quint64 traceId, quint64 sourceMs)
{
    if (m_cwLeftPaddleActive == down)
        return;

    m_cwLeftPaddleActive = down;
    pushCwPaddleState(source.isEmpty() ? QStringLiteral("cw:left-paddle") : source,
                      traceId, sourceMs);
}

void MainWindow::setCwRightPaddleState(bool down, const QString& source,
                                       quint64 traceId, quint64 sourceMs)
{
    if (m_cwRightPaddleActive == down)
        return;

    m_cwRightPaddleActive = down;
    pushCwPaddleState(source.isEmpty() ? QStringLiteral("cw:right-paddle") : source,
                      traceId, sourceMs);
}

void MainWindow::pushCwPaddleState(const QString& source,
                                   quint64 traceId, quint64 sourceMs)
{
    captureLocalCwPaddleInput(m_cwLeftPaddleActive || m_cwRightPaddleActive);
    const QString actionSource = source.isEmpty()
        ? QStringLiteral("cw:paddle")
        : source;

    m_lastCwPaddleTraceId.store(traceId, std::memory_order_relaxed);
    m_lastCwPaddleSourceMs.store(sourceMs, std::memory_order_relaxed);

    if (lcCw().isDebugEnabled()) {
        const quint64 now = cwTraceNowMs();
        qCDebug(lcCw).noquote().nospace()
            << "CW action paddle trace=" << traceId
            << " t=" << now << "ms"
            << " sinceSourceMs=" << (sourceMs ? static_cast<qint64>(now - sourceMs) : -1)
            << " source=" << actionSource
            << " leftDit=" << m_cwLeftPaddleActive
            << " rightDah=" << m_cwRightPaddleActive
            << " localIambic=" << (m_iambicKeyer && m_iambicKeyer->isRunning());
    }

    // No CW while TUNE is active (#5422): a press is dropped here so the
    // local keyer is never started against a tune carrier; a release (both
    // paddles up) still flows so nothing is left keyed. sendCwKey and
    // sendCwKeyEdge carry the same rule as the backstop for every caller.
    m_radioModel.setCwPaddleHeld(m_cwLeftPaddleActive || m_cwRightPaddleActive || m_serialCwPaddleHeld);
    if ((m_cwLeftPaddleActive || m_cwRightPaddleActive)
        && !m_radioModel.transmitModel().admitsCwKeyEdge(true)) {
        qCWarning(lcCw).noquote() << "CW paddle press refused: TUNE is active (#5422) source="
                                  << actionSource;
        return;
    }

    if (m_iambicKeyer && m_iambicKeyer->isRunning()) {
        m_iambicKeyer->setPaddleState(m_cwLeftPaddleActive, m_cwRightPaddleActive, m_cwPaddleInput);
    } else {
        m_radioModel.sendCwPaddle(m_cwLeftPaddleActive, m_cwRightPaddleActive,
                                  actionSource, traceId, sourceMs);
    }
}

void MainWindow::captureLocalCwPaddleInput(bool held)
{
    if (held && !m_cwPaddleInputHeld) {
        if (!m_cwPaddleController || !m_cwPaddleController->valid()) {
            m_cwPaddleController = std::make_shared<TxController>(&m_radioModel);
        }
        m_cwPaddleInput = m_cwPaddleController->capture(TxController::Activity::CwKey).request();
    }
    m_cwPaddleInputHeld = held;
}

// handleCwMomentaryShortcut() lives in MainWindow_Shortcuts.cpp (#3351 Phase 1c).
void MainWindow::showNetworkDiagnosticsDialog()
{
    // A CanonWindow (style guide, RFC #6226): always frameless, so it is not a
    // tracked persistent dialog; it saves its own geometry.
    if (!m_networkDiagnosticsDialog) {
#ifdef HAVE_WEBSOCKETS
        auto* dlg = new NetworkDiagnosticsDialog(&m_radioModel, m_audio,
                                                 m_networkDiagnosticsHistory, tciServer(), this);
#else
        auto* dlg = new NetworkDiagnosticsDialog(&m_radioModel, m_audio,
                                                 m_networkDiagnosticsHistory, nullptr, this);
#endif
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        m_networkDiagnosticsDialog = dlg;
    }
    m_networkDiagnosticsDialog->show();
    m_networkDiagnosticsDialog->raise();
    m_networkDiagnosticsDialog->activateWindow();
}

void MainWindow::showSystemInfoDialog()
{
    showOrRaisePersistent(m_systemInfoDialog, m_memoryHistory.get(), m_cpuHistory.get(),
                          m_uiTickLagMeter.get());
}

void MainWindow::showAgcCalibrationDialog(int sliceId)
{
    SliceModel* slice = m_radioModel.slice(sliceId);
    if (!slice) {
        return;
    }
    // Provide the measured RF noise floor for the slice's pan (quiet-spot guard).
    AgcCalibrationDialog::NoiseFloorFn floorFn = [this](SliceModel* s) -> float {
        SpectrumWidget* sw = s ? spectrumForSlice(s) : nullptr;
        return sw ? sw->noiseFloorDbm() : std::numeric_limits<float>::quiet_NaN();
    };
    // A canon dialog, so not showOrRaisePersistent(): that applies View →
    // Frameless Window, which a CanonWindow does not follow.
    if (!m_agcCalibrationDialog) {
        auto* dlg = new AgcCalibrationDialog(&m_radioModel, m_audio, floorFn, this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        m_agcCalibrationDialog = dlg;
    }
    m_agcCalibrationDialog->setSlice(slice);
    m_agcCalibrationDialog->show();
    m_agcCalibrationDialog->raise();
    m_agcCalibrationDialog->activateWindow();
}

// AX.25 dialog + KISS TNC startup live in MainWindow_DigitalModes.cpp (#3351 Phase 1e).
void MainWindow::showPropDashboard()
{
    showOrRaisePersistent(m_propDashboardDialog, m_propForecast);
}

// Slider shortcut lease + eventFilter() lives in MainWindow_Shortcuts.cpp (#3351 Phase 1c).
void MainWindow::toggleConnectionDialog()
{
    // ANAN-100D port: there is no connection window; "Connect to Radio"
    // (menu, shortcut, station label) connects now.
    connectRadioNow();
}

QJsonObject MainWindow::automationTxTimerSnapshot() const
{
    if (!m_titleBar)
        return QJsonObject{{QStringLiteral("visible"), false},
                           {QStringLiteral("running"), false}};
    return QJsonObject::fromVariantMap(m_titleBar->txTimerState());
}

QJsonObject MainWindow::automationAppletPanelSnapshot() const
{
    if (!m_appletPanel)
        return QJsonObject{{QStringLiteral("present"), false}};

    bool floating = false, dockedLeft = false, visible = false;
    appletPanelState(&floating, &dockedLeft, &visible);

    QJsonObject snapshot{
        {QStringLiteral("present"),  true},
        {QStringLiteral("floating"), floating},
        {QStringLiteral("side"),     dockedLeft ? QStringLiteral("left")
                                                : QStringLiteral("right")},
        {QStringLiteral("visible"),  visible},
    };
    // Geometry is what proves the panel actually landed where the state says
    // it did — a caller asserting only on the flags would miss a panel that
    // is "docked left" but zero-width.
    const QRect g = m_appletPanel->geometry();
    snapshot.insert(QStringLiteral("geometry"),
                    QJsonObject{{QStringLiteral("x"), g.x()},
                                {QStringLiteral("y"), g.y()},
                                {QStringLiteral("w"), g.width()},
                                {QStringLiteral("h"), g.height()}});
    if (m_splitter && !floating) {
        snapshot.insert(QStringLiteral("splitterIndex"),
                        m_splitter->indexOf(m_appletPanel));
        snapshot.insert(QStringLiteral("panIndex"),
                        m_splitter->indexOf(centralPanWidget()));
    }
    return snapshot;
}

bool MainWindow::automationAppletPanelAction(const QString& action,
                                             const QString& value,
                                             QString* error,
                                             std::function<void()>* activate)
{
    auto fail = [error](const QString& why) {
        if (error) *error = why;
        return false;
    };
    if (!m_appletPanel)
        return fail(QStringLiteral("applet panel not built"));

    // Validate now; the bridge runs the change on the next main-loop turn
    // (floating creates/destroys a top-level window).  The state is read
    // again at activation, not captured here, so a change that lands in
    // between is respected.
    auto later = [this, activate](std::function<void(bool, bool, bool)> apply) {
        if (activate) {
            *activate = [this, apply = std::move(apply)]() {
                bool floating = false, dockedLeft = false, visible = false;
                appletPanelState(&floating, &dockedLeft, &visible);
                apply(floating, dockedLeft, visible);
            };
        }
        return true;
    };

    if (action == QLatin1String("dock")) {
        if (value == QLatin1String("left"))
            return later([this](bool, bool, bool) { applyAppletPanelState(false, true, true); });
        if (value == QLatin1String("right"))
            return later([this](bool, bool, bool) { applyAppletPanelState(false, false, true); });
        return fail(QStringLiteral("dock needs left|right"));
    }
    if (action == QLatin1String("float")) {
        if (value == QLatin1String("on"))
            return later([this](bool, bool dockedLeft, bool) {
                applyAppletPanelState(true, dockedLeft, true);
            });
        if (value == QLatin1String("off"))
            return later([this](bool, bool dockedLeft, bool) {
                applyAppletPanelState(false, dockedLeft, true);
            });
        return fail(QStringLiteral("float needs on|off"));
    }
    if (action == QLatin1String("show")) {
        return later([this](bool floating, bool dockedLeft, bool) {
            applyAppletPanelState(floating, dockedLeft, true);
        });
    }
    if (action == QLatin1String("hide")) {
        // Hiding is only meaningful docked — a hidden float window is the
        // unreachable state applyAppletPanelState() refuses to represent.
        return later([this](bool, bool dockedLeft, bool) {
            applyAppletPanelState(false, dockedLeft, false);
        });
    }
    return fail(QStringLiteral("unknown applet action: ") + action);
}

QJsonObject MainWindow::automationTitleBarSnapshot() const
{
    if (!m_titleBar)
        return QJsonObject{{QStringLiteral("present"), false}};
    QJsonObject snapshot = QJsonObject::fromVariantMap(m_titleBar->barState());
    snapshot.insert(QStringLiteral("present"), true);
    return snapshot;
}

bool MainWindow::automationTitleBarAction(const QString& action,
                                          const QString& target,
                                          QString* error,
                                          std::function<void()>* activate)
{
    auto fail = [error](const QString& why) {
        if (error) *error = why;
        return false;
    };
    auto later = [activate](std::function<void()> run) {
        if (activate) *activate = std::move(run);
        return true;
    };
    if (!m_titleBar) {
        return fail(QStringLiteral("no title bar"));
    }
    RadioTabBar* tabs = m_titleBar->radioTabBar();
    if (!tabs) {
        return fail(QStringLiteral("no radio tab bar"));
    }

    if (action == QLatin1String("selectRadio")) {
        if (target.isEmpty()) {
            return fail(QStringLiteral("selectRadio needs a radio id"));
        }
        // Drive the real tab widget rather than the model behind it: the point
        // of the verb is to prove the control the operator clicks works, and a
        // model-only path would pass even if the tab were unreachable.
        const auto tabWidgets = tabs->findChildren<RadioTab*>();
        for (RadioTab* tab : tabWidgets) {
            if (tab->entry().id == target) {
                // A hidden tab (removed from the strip, or compacted away)
                // is one the operator cannot click either.
                if (!tab->isVisible()) {
                    return fail(QStringLiteral("radio tab '") + target
                                + QStringLiteral("' is not visible"));
                }
                // Discovery can rebuild the strip before the deferred turn.
                const QPointer<RadioTab> guarded(tab);
                return later([guarded]() {
                    if (guarded) guarded->click();
                });
            }
        }
        return fail(QStringLiteral("no radio tab with id '") + target
                    + QStringLiteral("'"));
    }
    if (action == QLatin1String("showDiscovery")) {
        const QPointer<RadioTabBar> guarded(tabs);
        return later([guarded]() {
            if (guarded) guarded->showDiscoveryPopover();
        });
    }
    if (action == QLatin1String("minimize") || action == QLatin1String("maximize")
        || action == QLatin1String("close")) {
        return later([this, action]() {
            WindowCaptionButtons* caption = m_titleBar ? m_titleBar->captionButtons() : nullptr;
            if (!caption || !caption->isVisible()) {
                if (action == QLatin1String("minimize")) {
                    showMinimized();
                } else if (action == QLatin1String("maximize")) {
                    if (m_titleBar && m_titleBar->isMinimalMode()) {
                        toggleMinimalMode(false);
                    } else if (isMaximized()) {
                        showNormal();
                    } else {
                        showMaximized();
                    }
                } else {
                    close();
                }
                return;
            }
            if (action == QLatin1String("minimize")) emit caption->minimizeRequested();
            else if (action == QLatin1String("maximize")) emit caption->maximizeRestoreRequested();
            else emit caption->closeRequested();
        });
    }
    return fail(QStringLiteral("unknown titlebar action '") + action
                + QStringLiteral("'"));
}

// The agent automation-bridge lifecycle (startAutomationBridge / stop /
// isRunning / endpoint / setAutomationBridgeToken / setAutomationTxAllowed)
// lives in MainWindow_Session.cpp with the rest of the session/subsystem
// wiring — not in this monolith. automationTxTimerSnapshot above is the
// per-frame status accessor and stays here with the other automation*
// snapshot accessors.

void MainWindow::showConnectionDialog()
{
    // ANAN-100D port (operator, 29.10): the connection window is gone -- the
    // radio is found and connected automatically and the state is shown in
    // the title bar (setLinkState()). Every former caller (startup, failures,
    // the reconnect prompt, automation) now leaves it to the automatic path.
    // ConnectionPanel stays as the hidden list of discovered radios.
}

void MainWindow::hideConnectionDialog()
{
    if (m_connPanel) {
        m_connPanel->hide();
    }
}

void MainWindow::showMemoryDialog()
{
    const bool wasFresh = !m_memoryDialog;
    showOrRaisePersistent(m_memoryDialog, &m_radioModel);
    if (wasFresh && m_memoryDialog) {
        connect(m_memoryDialog.data(), &MemoryDialog::memoryActivated,
                this, [this](int memoryIndex) { activateMemorySpot(memoryIndex); });
        connect(m_memoryDialog.data(), &QObject::destroyed, this, [this] {
            if (m_shuttingDown)
                return;
            auto& s = AppSettings::instance();
            s.setValue("MemoryDialogOpen", "False");
            s.save();
        });
    }
}

SliceModel* MainWindow::preferredMemorySlice(const QString& preferredPanId) const
{
    if (preferredPanId.isEmpty())
        return activeSlice();

    if (auto* slice = activeSlice(); slice && slice->panId() == preferredPanId)
        return slice;

    for (auto* slice : m_radioModel.slices()) {
        if (slice && slice->panId() == preferredPanId)
            return slice;
    }

    return nullptr;
}

void MainWindow::showQuickAddMemoryDialog(const QString& preferredPanId)
{
    auto* slice = preferredMemorySlice(preferredPanId);
    if (!slice) {
        statusBar()->showMessage(
            preferredPanId.isEmpty()
                ? "Open a slice before saving a memory."
                : "Open a slice on this pan before saving a memory.",
            3000);
        return;
    }

    const int sliceId = slice->sliceId();
    const QString frequencyText = QString::number(slice->frequency(), 'f', 6);
    const QString summaryText = QString("%1  |  Filter %2 to %3 Hz")
        .arg(slice->mode())
        .arg(slice->filterLow())
        .arg(slice->filterHigh());

    QDialog dialog(this);
    dialog.setWindowTitle("Save Memory");
    dialog.setModal(true);
    dialog.setMinimumWidth(360);

    auto* root = new QVBoxLayout(&dialog);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(10);

    auto* nameLabel = new QLabel("Name:", &dialog);
    root->addWidget(nameLabel);

    auto* nameEdit = new QLineEdit(&dialog);
    nameEdit->setPlaceholderText("Enter a memory name");
    root->addWidget(nameEdit);

    auto* freqLabel = new QLabel(QString("Current Frequency: %1 MHz").arg(frequencyText), &dialog);
    AetherSDR::ThemeManager::instance().applyStyleSheet(freqLabel, "QLabel { color: {{color.text.primary}}; font-size: 12px; }");
    root->addWidget(freqLabel);

    auto* summaryLabel = new QLabel(summaryText, &dialog);
    summaryLabel->setStyleSheet("QLabel { color: #70879b; font-size: 11px; }");
    root->addWidget(summaryLabel);

    auto* buttonRow = new QHBoxLayout;
    buttonRow->addStretch(1);

    auto* cancelButton = new QPushButton("Cancel", &dialog);
    cancelButton->setAutoDefault(false);
    buttonRow->addWidget(cancelButton);

    auto* saveButton = new QPushButton("Save", &dialog);
    saveButton->setDefault(true);
    saveButton->setEnabled(false);
    buttonRow->addWidget(saveButton);
    root->addLayout(buttonRow);

    connect(cancelButton, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(nameEdit, &QLineEdit::textChanged, &dialog, [saveButton](const QString& text) {
        saveButton->setEnabled(!text.trimmed().isEmpty());
    });

    const QPointer<QDialog> dialogGuard(&dialog);
    connect(saveButton, &QPushButton::clicked, &dialog, [this,
                                                         sliceId,
                                                         dialogGuard,
                                                         nameEdit,
                                                         saveButton,
                                                         cancelButton]() {
        auto* currentSlice = m_radioModel.slice(sliceId);
        if (!currentSlice) {
            QMessageBox::warning(this, "Save Memory",
                                 "That slice is no longer available.");
            return;
        }

        saveButton->setEnabled(false);
        cancelButton->setEnabled(false);
        nameEdit->setEnabled(false);

        const QString name = nameEdit->text().trimmed();
        createMemoryFromSlice(&m_radioModel, currentSlice, name, dialogGuard.data(),
            [this, dialogGuard, nameEdit, saveButton, cancelButton, name](int code, const QString& body, int) {
            if (!dialogGuard)
                return;

            if (code == 0) {
                statusBar()->showMessage(
                    QString("Saved \"%1\" to memories.").arg(name),
                    3000);
                dialogGuard->accept();
                return;
            }

            QMessageBox::warning(dialogGuard, "Save Memory",
                                 body.isEmpty()
                                     ? "Couldn't save the current slice to memory."
                                     : body);
            nameEdit->setEnabled(true);
            saveButton->setEnabled(!nameEdit->text().trimmed().isEmpty());
            cancelButton->setEnabled(true);
            nameEdit->setFocus(Qt::OtherFocusReason);
            nameEdit->selectAll();
        });
    });

    nameEdit->setFocus(Qt::OtherFocusReason);
    dialog.exec();
}

void MainWindow::updatePaTempLabel()
{
    const auto& meters = m_radioModel.meterModel();
    if (m_paCurrentStatusPreferred && meters.hasPaCurrentMeter()) {
        // isMox() is required here (#5306): m_mox is set from the radio's status
        // (TransmitModel.cpp), m_transmitting only by client setMox(), so keying
        // an Icom at the radio sets only m_mox. Same predicate as the other
        // keyed-state checks: isTransmitting() || isTuning() || isMox().
        const bool liveTxCurrent =
            (m_radioModel.transmitModel().isTransmitting()
             || m_radioModel.transmitModel().isTuning()
             || m_radioModel.transmitModel().isMox())
            && meters.hasPaCurrent();
        m_paTempLabel->setText(liveTxCurrent
            ? QString("Id %1 A").arg(meters.paCurrent(), 0, 'f', 1)
            : QStringLiteral("Id —"));
        m_paTempLabel->setToolTip(QStringLiteral("PA drain current"));
        return;
    }
    const QString unit = m_paTempUseFahrenheit ? "F" : "C";
    if (!m_hasPaTempTelemetry) {
        m_paTempLabel->setText(QString("PA --\u00B0%1").arg(unit));
    } else if (m_paTempUseFahrenheit) {
        const float paTempF = (m_lastPaTempC * 9.0f / 5.0f) + 32.0f;
        m_paTempLabel->setText(QString("PA %1\u00B0F").arg(paTempF, 0, 'f', 1));
    } else {
        m_paTempLabel->setText(QString("PA %1\u00B0C").arg(m_lastPaTempC, 0, 'f', 1));
    }

    m_paTempLabel->setToolTip(
        QString("PA temperature\nClick to switch to %1")
            .arg(m_paTempUseFahrenheit ? "Celsius (\u00B0C)" : "Fahrenheit (\u00B0F)"));
}

void MainWindow::setPaTempDisplayUnit(bool useFahrenheit)
{
    if (m_paTempUseFahrenheit == useFahrenheit)
        return;

    m_paTempUseFahrenheit = useFahrenheit;
    auto& settings = AppSettings::instance();
    settings.setValue(kPaTempUnitSettingKey, useFahrenheit ? "Fahrenheit" : "Celsius");
    settings.save();
    updatePaTempLabel();
}

// ─── Audio thread helpers (#502) ─────────────────────────────────────────────
// These invoke AudioEngine methods on the audio worker thread.

void MainWindow::updatePcAudioTooltip()
{
    if (!m_titleBar || !m_audio)
        return;

    auto describeDevice = [](const QAudioDevice& selected,
                             const QAudioDevice& defaultDevice) {
        const bool usingDefault = selected.isNull();
        const QAudioDevice device = usingDefault ? defaultDevice : selected;
        const QString name = device.description().trimmed();

        if (device.isNull() || name.isEmpty())
            return MainWindow::tr("Unavailable");

        return usingDefault
            ? MainWindow::tr("%1 (system default)").arg(name)
            : name;
    };

    const QAudioDevice inputDevice = m_audio->inputDevice();
    const QAudioDevice outputDevice = m_audio->outputDevice();
    m_titleBar->setPcAudioDevices(
        describeDevice(inputDevice, QMediaDevices::defaultAudioInput()),
        describeDevice(outputDevice, QMediaDevices::defaultAudioOutput()));
}

void MainWindow::audioStartRx()
{
    QMetaObject::invokeMethod(m_audio, &AudioEngine::startRxStream);
}

void MainWindow::audioStopRx()
{
    QMetaObject::invokeMethod(m_audio, &AudioEngine::stopRxStream);
}

void MainWindow::audioStartTx(const QHostAddress& addr, quint16 port)
{
    QMetaObject::invokeMethod(m_audio, [this, addr, port]() {
        m_audio->startTxStream(addr, port);
    });
}

void MainWindow::audioStopTx()
{
    QMetaObject::invokeMethod(m_audio, &AudioEngine::stopTxStream);
}

void MainWindow::setupAudioDeviceChangeMonitor()
{
    m_knownAudioInputIds =
        arrivalAudioDeviceIds(enumeratedAudioDeviceIds(QMediaDevices::audioInputs()));
    m_knownAudioOutputIds =
        arrivalAudioDeviceIds(enumeratedAudioDeviceIds(QMediaDevices::audioOutputs()));
    m_knownDefaultAudioInputId = QMediaDevices::defaultAudioInput().id();
    m_knownDefaultAudioOutputId = QMediaDevices::defaultAudioOutput().id();

    m_audioDeviceChangeTimer.setSingleShot(true);
    m_audioDeviceChangeTimer.setInterval(750);
    connect(&m_audioDeviceChangeTimer, &QTimer::timeout,
            this, &MainWindow::handleAudioDeviceListChanged);

    m_audioDeviceMonitor = new QMediaDevices(this);
    connect(m_audioDeviceMonitor, &QMediaDevices::audioInputsChanged,
            this, &MainWindow::scheduleAudioDeviceChangeCheck);
    connect(m_audioDeviceMonitor, &QMediaDevices::audioOutputsChanged,
            this, &MainWindow::scheduleAudioDeviceChangeCheck);
}

void MainWindow::scheduleAudioDeviceChangeCheck()
{
    if (m_shuttingDown)
        return;
    m_audioDeviceChangeTimer.start();
}

void MainWindow::handleAudioDeviceListChanged()
{
    if (!m_audio || m_shuttingDown)
        return;

    if (m_audioDeviceDialogOpen) {
        m_audioDeviceChangeTimer.start();
        return;
    }

    const QList<QAudioDevice> inputDevices = QMediaDevices::audioInputs();
    const QList<QAudioDevice> outputDevices = QMediaDevices::audioOutputs();
    const QAudioDevice defaultInput = QMediaDevices::defaultAudioInput();
    const QAudioDevice defaultOutput = QMediaDevices::defaultAudioOutput();
    const QByteArray currentDefaultInputId = defaultInput.id();
    const QByteArray currentDefaultOutputId = defaultOutput.id();
    const QList<QByteArray> presentInputIds = enumeratedAudioDeviceIds(inputDevices);
    const QList<QByteArray> presentOutputIds = enumeratedAudioDeviceIds(outputDevices);
    const bool defaultInputChanged =
        currentDefaultInputId != m_knownDefaultAudioInputId;
    const bool defaultOutputChanged =
        currentDefaultOutputId != m_knownDefaultAudioOutputId;

    const QAudioDevice currentInput = m_audio->inputDevice();
    const QAudioDevice currentOutput = m_audio->outputDevice();
    // The saved ids are the operator's preference; the engine's devices are
    // what this run plays on. A missing device re-points the engine only.
    const AppSettings& savedChoice = AppSettings::instance();
    const QByteArray preferredInputId =
        savedChoice.value("AudioInputDeviceId", "").toByteArray();
    const QByteArray preferredOutputId =
        savedChoice.value("AudioOutputDeviceId", "").toByteArray();
    // Presence is asked of every enumerable id; only arrivals skip the churn.
    const AudioDeviceListChange inputChange = audioDeviceListChange({
        .enumeratedIds = presentInputIds,
        .knownArrivalIds = m_knownAudioInputIds,
        .defaultChanged = defaultInputChanged,
        .liveId = currentInput.id(),
        .preferredId = preferredInputId});
    const AudioDeviceListChange outputChange = audioDeviceListChange({
        .enumeratedIds = presentOutputIds,
        .knownArrivalIds = m_knownAudioOutputIds,
        .defaultChanged = defaultOutputChanged,
        .liveId = currentOutput.id(),
        .preferredId = preferredOutputId});
    const QList<QByteArray>& addedInputIds = inputChange.addedIds;
    const QList<QByteArray>& addedOutputIds = outputChange.addedIds;
    m_knownAudioInputIds = inputChange.arrivalIds;
    m_knownAudioOutputIds = outputChange.arrivalIds;
    m_knownDefaultAudioInputId = currentDefaultInputId;
    m_knownDefaultAudioOutputId = currentDefaultOutputId;

    const AudioDeviceDecision inputDecision = decideAudioDeviceChange(inputChange);
    const AudioDeviceDecision outputDecision = decideAudioDeviceChange(outputChange);
    const bool resetInput =
        inputDecision.action == AudioDeviceAction::FollowDefault;
    const bool resetOutput =
        outputDecision.action == AudioDeviceAction::FollowDefault;
    const QAudioDevice restoreInput =
        inputDecision.action == AudioDeviceAction::RestorePreferred
            ? audioDeviceById(inputDevices, preferredInputId)
            : QAudioDevice{};
    const QAudioDevice restoreOutput =
        outputDecision.action == AudioDeviceAction::RestorePreferred
            ? audioDeviceById(outputDevices, preferredOutputId)
            : QAudioDevice{};
    const bool pcMicInUse = m_radioModel.isConnected()
        && m_radioModel.transmitModel().micSelection() == "PC";
    const auto applyFallback = [&]() {
        resetMissingAudioDevicesToDefault(resetInput,
                                          resetOutput,
                                          resetInput && pcMicInUse);
        restorePreferredAudioDevices(restoreInput,
                                     restoreOutput,
                                     !restoreInput.isNull() && pcMicInUse);
    };

    const bool deviceAdded = !addedInputIds.isEmpty() || !addedOutputIds.isEmpty();
    if (!audioDeviceChoiceRequired(deviceAdded, inputDecision, outputDecision)) {
        applyFallback();
        return;
    }

    const bool suppressAudioDeviceNotifications =
        AppSettings::instance()
            .value(kSuppressAudioDeviceNotificationsKey, "False")
            .toString() == "True";
    if (suppressAudioDeviceNotifications) {
        applyFallback();
        return;
    }

    m_audioDeviceDialogOpen = true;
    AudioDeviceChangeDialog dialog(inputDevices,
                                   outputDevices,
                                   restoreInput.isNull() ? currentInput : restoreInput,
                                   restoreOutput.isNull() ? currentOutput : restoreOutput,
                                   addedInputIds,
                                   addedOutputIds,
                                   this);
    const int result = dialog.exec();
    m_audioDeviceDialogOpen = false;

    if (dialog.dontAskAgainChecked()) {
        auto& settings = AppSettings::instance();
        settings.setValue(kSuppressAudioDeviceNotificationsKey, "True");
        settings.save();
    }

    if (result == QDialog::Accepted) {
        const QAudioDevice selectedInput = dialog.selectedInputDevice();
        const QAudioDevice selectedOutput = dialog.selectedOutputDevice();
        const bool inputChanged =
            !sameAudioDeviceSelection(currentInput, selectedInput);
        const bool reinitializePcInput = inputChanged
            && m_radioModel.isConnected()
            && m_radioModel.transmitModel().micSelection() == "PC";
        // "System default" beside an absent saved device keeps the saved id.
        applyAudioDeviceSelection(
            selectedInput,
            selectedOutput,
            acceptedAudioDeviceSelection(selectedInput.id(), preferredInputId,
                                         presentInputIds),
            acceptedAudioDeviceSelection(selectedOutput.id(), preferredOutputId,
                                         presentOutputIds),
            reinitializePcInput);
    } else {
        applyFallback();
    }
}

void MainWindow::applyAudioDeviceSelection(const QAudioDevice& inputDevice,
                                           const QAudioDevice& outputDevice,
                                           AudioDeviceSelection inputSelection,
                                           AudioDeviceSelection outputSelection,
                                           bool reinitializePcInput)
{
    if (!m_audio)
        return;

    QPointer<AudioEngine> audio = m_audio;
    const QHostAddress radioAddress = m_radioModel.radioAddress();
    const bool restartCapture = reinitializePcInput && !radioAddress.isNull();
    QMetaObject::invokeMethod(m_audio, [audio,
                                        inputDevice,
                                        outputDevice,
                                        inputSelection,
                                        outputSelection,
                                        restartCapture,
                                        radioAddress]() {
        if (!audio)
            return;
        audio->setInputDevice(inputDevice, inputSelection);
        audio->setOutputDevice(outputDevice, outputSelection);
        if (restartCapture && !audio->isTxStreaming())
            audio->startTxStream(radioAddress, 4991);
    }, Qt::QueuedConnection);
}

void MainWindow::resetMissingAudioDevicesToDefault(bool resetInput,
                                                   bool resetOutput,
                                                   bool reinitializePcInput)
{
    if (!m_audio || (!resetInput && !resetOutput))
        return;

    QPointer<AudioEngine> audio = m_audio;
    const QHostAddress radioAddress = m_radioModel.radioAddress();
    const bool restartCapture = reinitializePcInput && !radioAddress.isNull();
    QMetaObject::invokeMethod(m_audio, [audio,
                                        resetInput,
                                        resetOutput,
                                        restartCapture,
                                        radioAddress]() {
        if (!audio)
            return;
        if (resetInput)
            audio->setInputDevice(QAudioDevice{}, AudioDeviceSelection::Fallback);
        if (resetOutput)
            audio->setOutputDevice(QAudioDevice{}, AudioDeviceSelection::Fallback);
        if (restartCapture && !audio->isTxStreaming())
            audio->startTxStream(radioAddress, 4991);
    }, Qt::QueuedConnection);
}

// Re-points the engine at the saved device that came back. A null device
// leaves that direction alone; the saved id already names it, so nothing is
// written.
void MainWindow::restorePreferredAudioDevices(const QAudioDevice& inputDevice,
                                              const QAudioDevice& outputDevice,
                                              bool reinitializePcInput)
{
    if (!m_audio || (inputDevice.isNull() && outputDevice.isNull()))
        return;

    QPointer<AudioEngine> audio = m_audio;
    const QHostAddress radioAddress = m_radioModel.radioAddress();
    const bool restartCapture = reinitializePcInput && !radioAddress.isNull();
    QMetaObject::invokeMethod(m_audio, [audio,
                                        inputDevice,
                                        outputDevice,
                                        restartCapture,
                                        radioAddress]() {
        if (!audio)
            return;
        if (!inputDevice.isNull())
            audio->setInputDevice(inputDevice, AudioDeviceSelection::Fallback);
        if (!outputDevice.isNull())
            audio->setOutputDevice(outputDevice, AudioDeviceSelection::Fallback);
        if (restartCapture && !audio->isTxStreaming())
            audio->startTxStream(radioAddress, 4991);
    }, Qt::QueuedConnection);
}

// ─── UI Construction ──────────────────────────────────────────────────────────

// buildMenuBar() lives in MainWindow_Menus.cpp (#3351 Phase 1b).

void MainWindow::buildUI()
{
    // ── Title bar + central splitter ─────────────────────────────────────────
    m_titleBar = new TitleBar(this);
    // Embed the menu bar into the title bar (left side)
    m_titleBar->setMenuBar(menuBar());
    updatePcAudioTooltip();
    connect(m_audio, &AudioEngine::inputDeviceChanged,
            this, &MainWindow::updatePcAudioTooltip, Qt::QueuedConnection);
    connect(m_audio, &AudioEngine::outputDeviceChanged,
            this, &MainWindow::updatePcAudioTooltip, Qt::QueuedConnection);
    connect(m_titleBar, &TitleBar::multiFlexClicked,
            this, &MainWindow::showMultiFlexDialog);
    connect(m_titleBar, &TitleBar::updateBadgeClicked,
            this, [this] { showUpdatesWindow(false); });
    restoreKnownUpdate();
    connect(m_titleBar, &TitleBar::minimalModeRequested,
            this, &MainWindow::toggleMinimalModeFromAction);
    connect(m_titleBar, &TitleBar::minimalModeWindowedExitRequested, this, [this]() {
        toggleMinimalMode(false);
    });
    // Title-bar dock-side click: clicking the active-side icon hides the
    // applet panel; clicking the inactive-side icon moves it there (and
    // shows it if hidden).
    auto handleDockClick = [this](bool wantLeft) {
        bool floating = false, dockedLeft = false, visible = false;
        appletPanelState(&floating, &dockedLeft, &visible);
        // Clicking the wall the panel already occupies is the "hide" gesture.
        // That only reads as "hide" when the panel is genuinely docked there
        // and on screen — while floating, or while hidden, the same click
        // means "bring it back to this wall", which is why the floating case
        // must not fall through to the hide branch.
        // Build 894: from two-panel mode a side icon means "one panel, on
        // this wall" -- never the hide gesture.
        if (m_dualPanelsActive) {
            setDualPanels(false);
            applyAppletPanelState(/*floating=*/false, wantLeft, true);
            return;
        }
        const bool alreadyThere = !floating && visible && dockedLeft == wantLeft;
        applyAppletPanelState(/*floating=*/false, wantLeft, !alreadyThere);
    };
    connect(m_titleBar, &TitleBar::dockAppletLeftRequested,  this, [handleDockClick]() { handleDockClick(true);  });
    connect(m_titleBar, &TitleBar::dockAppletRightRequested, this, [handleDockClick]() { handleDockClick(false); });
    // Build 894: the both-sides icon -- two panels (the main one stays on its
    // wall); clicked while both are shown, it hides them, as the side icons do.
    connect(m_titleBar, &TitleBar::dockAppletBothRequested, this, [this]() {
        bool floating = false, dockedLeft = false, visible = false;
        appletPanelState(&floating, &dockedLeft, &visible);
        if (m_dualPanelsActive && visible && !floating) {
            applyAppletPanelState(false, dockedLeft, false);
            return;
        }
        setDualPanels(true);
        applyAppletPanelState(false, dockedLeft, true);
    });
    // Pop-out icon: flip only the floating field, leaving the wall alone, so
    // the icon, the Ctrl+Shift+S shortcut and the float-window close-X all
    // agree on what one activation does.
    connect(m_titleBar, &TitleBar::popOutAppletRequested, this, [this]() {
        bool floating = false, dockedLeft = false, visible = false;
        appletPanelState(&floating, &dockedLeft, &visible);
        applyAppletPanelState(!floating, dockedLeft, true);
    });

    m_splitter = new QSplitter(Qt::Horizontal, this);
    m_splitter->setHandleWidth(0);

    auto* central = new QWidget(this);
    central->setObjectName(QStringLiteral("mainCentralWidget"));
    auto* vbox = new QVBoxLayout(central);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(0);
    vbox->addWidget(m_titleBar);
    vbox->addWidget(m_splitter, 1);
    setCentralWidget(central);

    auto* splitter = m_splitter;

    // Connection panel — a modeless CanonWindow dialog, always frameless.
    m_connPanel = new ConnectionPanel(this);
    // Sizing belongs to the panel now. It sets these same two values in its own
    // constructor and then adjusts them per screen in fitToScreen(), which
    // every show path here runs first — a hardcoded pair at this level went
    // stale the moment the panel gained a row, and that is what #4515 was.
    m_connPanel->hide();

    // CWX panel — left of spectrum, hidden by default
    m_cwxPanel = new CwxPanel(&m_radioModel.cwxModel(), splitter);
    m_cwxPanel->setTxControllerProvider([this] { return m_radioModel.localTxController(); });
    // Provide state probes so CWX can guard its F1-F12 / ESC app-wide
    // shortcuts on the TX slice's mode + transmit state.  CWX keys the TX
    // slice, so the mode guard follows it, not the selected RX slice — matching
    // the indicator's availability (#1552, #4173).
    m_cwxPanel->setTxModeProvider([this]() {
        auto* s = m_radioModel.txSlice();
        return s ? s->mode() : QString();
    });
    m_cwxPanel->setTransmittingProvider([this]() {
        return m_radioModel.transmitModel().isTransmitting();
    });
    splitter->addWidget(m_cwxPanel);
    m_cwxPanel->hide();

    // DVK panel — left of spectrum, hidden by default (mutually exclusive with CWX).
    // The panel drives a VoiceKeyer. The radio DVK asks for WAV import/export by
    // signal; the Flex transfer that carries it is wired here, where that wire
    // code is already in reach.
    auto& dvkModel = m_radioModel.dvkModel();
    auto* dvkTransfer = new DvkWavTransfer(&m_radioModel, this);
    connect(&dvkModel, &DvkModel::wavUploadRequested, dvkTransfer, &DvkWavTransfer::upload);
    connect(&dvkModel, &DvkModel::wavDownloadRequested, dvkTransfer, &DvkWavTransfer::download);
    connect(dvkTransfer, &DvkWavTransfer::statusChanged, &dvkModel, &VoiceKeyer::transferStatusChanged);
    connect(dvkTransfer, &DvkWavTransfer::finished, &dvkModel, &VoiceKeyer::transferFinished);
    // isBusy(), not isTransferring(): the radio's file server answers 50000053
    // for ~2.2 s after an upload's socket closes (fw 4.2.20), and re-enabling
    // Import/Export/Clear inside that window is what the panel's old guard
    // prevented.
    dvkModel.setWavTransferBusyProbe([transfer = QPointer<DvkWavTransfer>(dvkTransfer)] {
        return transfer && transfer->isBusy();
    });
    m_dvkPanel = new DvkPanel(m_voiceKeyer->bound(), splitter);
    splitter->addWidget(m_dvkPanel);
    applyVoiceKeyerSource();  // Local may already be the saved choice
    m_dvkPanel->hide();

    // Centre — panadapter stack (one or more FFT + waterfall panes)
    m_panStack = new PanadapterStack(splitter);
    m_panApplet = nullptr;  // ensure setActivePanApplet sees a change
    setActivePanApplet(m_panStack->addPanadapter(PanSliceTitle::kPlaceholderPanId));
    splitter->addWidget(m_panStack);

    // A panadapter created AFTER the initial connect (Add Panadapter, layout
    // switch, band-recall) never goes through onConnectionStateChanged()'s
    // loop over allApplets() -- it comes up with QPushButton's default
    // enabled state, silently reopening the exact no-op-click gap
    // setBandSegmentZoomAvailable() exists to close, until the next
    // connect/disconnect happens to re-sync it. panAdded fires once per
    // applet "however it was created" (see its own comment on
    // PanadapterStack::panAdded), so this is the one place that reliably
    // catches every creation path.
    connect(m_panStack, &PanadapterStack::panAdded, this, [this](const QString& panId) {
        auto* applet = m_panStack->panadapter(panId);
        if (!applet || !applet->spectrumWidget()) {
            return;
        }
        applet->spectrumWidget()->setBandSegmentZoomAvailable(
            bandSegmentZoomAvailable(
                m_radioModel.isConnected(),
                m_radioModel.backendCapabilities().panZoomModes.has_value()));
        // The two capability switches onConnectionStateChanged() applies for
        // the same reason: a pan created after connect would otherwise keep
        // the widget defaults (no edge crop, client EMA on) until the next
        // connect/disconnect -- on a G2 that is the double averaging
        // RadioCapabilities::backendPanAveraging exists to remove.
        const bool connected = m_radioModel.isConnected();
        const RadioCapabilities caps = m_radioModel.backendCapabilities();
        applet->spectrumWidget()->setPanEdgeTaperEnabled(
            connected && caps.hasDdcPanEdgeRolloff);
        applet->spectrumWidget()->setClientFftSmoothingEnabled(
            AetherSDR::clientFftSmoothingEnabled(
                connected, caps.backendPanAveraging.has_value()));
        // A new pane changes WHICH pane carries a radio-wide span control,
        // not only this one's (#5750), so the whole stack is re-derived.
        syncPanSpanControlPlacement();
    });
    // Removing or re-keying a pane can take the span control's owner with
    // it; re-derive so exactly one pane still carries it (#5750).
    connect(m_panStack, &PanadapterStack::panRemoved, this,
            [this](const QString&) { syncPanSpanControlPlacement(); });
    connect(m_panStack, &PanadapterStack::panRekeyed, this,
            [this](const QString&, const QString&) { syncPanSpanControlPlacement(); });
    // Floating, docking, a layout rearrange and a canvas loan change which
    // docked pane comes first, and so the fallback owner (#5750).
    connect(m_panStack, &PanadapterStack::panFloated, this,
            [this](const QString&) { syncPanSpanControlPlacement(); });
    connect(m_panStack, &PanadapterStack::panDocked, this,
            [this](const QString&) { syncPanSpanControlPlacement(); });
    connect(m_panStack, &PanadapterStack::dockedArrangementChanged, this,
            [this]() { syncPanSpanControlPlacement(); });

    // Band stack panel signal wiring
    auto* bsPanel = m_panStack->bandStackPanel();

    connect(bsPanel, &BandStackPanel::addRequested, this, [this]() {
        auto* slice = activeSlice();
        if (!slice) return;
        BandStackEntry entry;
        entry.frequencyMhz = slice->frequency();
        entry.mode = slice->mode();
        entry.filterLow = slice->filterLow();
        entry.filterHigh = slice->filterHigh();
        entry.rxAntenna = slice->rxAntenna();
        entry.txAntenna = slice->txAntenna();
        entry.agcMode = slice->agcMode();
        entry.agcThreshold = slice->agcThreshold();
        entry.audioGain = static_cast<int>(slice->audioGain());
        entry.nbOn = slice->nbOn();
        entry.nbLevel = slice->nbLevel();
        entry.nrOn = slice->nrOn();
        entry.nrLevel = slice->nrLevel();
        entry.createdAtMs = QDateTime::currentMSecsSinceEpoch();
        if (auto* pan = m_radioModel.activePanadapter()) {
            entry.wnbOn = pan->wnbActive();
            entry.wnbLevel = pan->wnbLevel();
        }
        captureBandStackView(slice, entry);   // build 269
        // Build 452: the common recall snapshot (empty on a Flex).
        entry.recallJson = RecallSnapshot::toText(RecallSnapshot::capture(m_radioModel, slice));

        BandStackSettings::instance().addEntry(m_radioModel.settingsScope(), entry);
        m_panStack->bandStackPanel()->loadBookmarks(
            m_radioModel.settingsScope(), m_bandPlanMgr);
    });
    connect(bsPanel, &BandStackPanel::recallRequested, this,
            [this](const BandStackEntry& e) {
        auto* slice = activeSlice();
        if (!slice) return;
        // Build 269: the receiver rate first (it resets the zoom), and the
        // rest once the radio has taken it.
        const int rateNow = anan::AnanUiState::instance().sampleRateHz;
        if (e.sampleRateHz > 0 && rateNow > 0 && e.sampleRateHz != rateNow
            && m_radioModel.backendDeclaresExtension(QStringLiteral("hl2"))) {
            m_radioModel.invokeBackendExtension(QStringLiteral("hl2"), QStringLiteral("anan.rate"), 0,
                                                QVariant(e.sampleRateHz));
            const int sliceId = slice->sliceId();
            QTimer::singleShot(250, this, [this, e, sliceId] {
                if (SliceModel* s = activeSlice(); s && s->sliceId() == sliceId)
                    recallBandStackEntry(s, e);
            });
            return;
        }
        recallBandStackEntry(slice, e);
    });
    connect(bsPanel, &BandStackPanel::removeRequested, this,
            [this](int index) {
        BandStackSettings::instance().removeEntry(m_radioModel.settingsScope(), index);
        m_panStack->bandStackPanel()->loadBookmarks(
            m_radioModel.settingsScope(), m_bandPlanMgr);
    });

    // Clear All — with confirmation to avoid accidental loss during contests
    connect(bsPanel, &BandStackPanel::clearAllRequested, this, [this]() {
        if (BandStackSettings::instance().entries(m_radioModel.settingsScope()).isEmpty())
            return;
        auto answer = QMessageBox::question(
            this, "Clear All Bookmarks",
            "Remove all band stack bookmarks?",
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes) return;
        BandStackSettings::instance().clearAllEntries(m_radioModel.settingsScope());
        m_panStack->bandStackPanel()->loadBookmarks(
            m_radioModel.settingsScope(), m_bandPlanMgr);
    });

    // Clear band bookmarks (from grouped header right-click)
    connect(bsPanel, &BandStackPanel::clearBandRequested, this,
            [this](double lowMhz, double highMhz) {
        BandStackSettings::instance().clearBandEntries(
            m_radioModel.settingsScope(), lowMhz, highMhz);
        m_panStack->bandStackPanel()->loadBookmarks(
            m_radioModel.settingsScope(), m_bandPlanMgr);
    });

    // Group by band toggle
    connect(bsPanel, &BandStackPanel::groupByBandChanged, this, [](bool grouped) {
        BandStackSettings::instance().setGroupByBand(grouped);
    });

    // Auto-expiry setting changed
    connect(bsPanel, &BandStackPanel::autoExpiryChanged, this, [](int minutes) {
        BandStackSettings::instance().setAutoExpiryMinutes(minutes);
    });

    // Auto-save dwell setting changed
    connect(bsPanel, &BandStackPanel::autoSaveDwellChanged, this, [this](int seconds) {
        BandStackSettings::instance().setAutoSaveDwellSeconds(seconds);
        if (!m_bsAutoSaveTimer) return;
        if (seconds <= 0) {
            m_bsAutoSaveTimer->stop();
        } else {
            m_bsAutoSaveTimer->setInterval(seconds * 1000);
            m_bsAutoSaveTimer->start();
        }
    });

    // Auto-expiry timer — runs every 30s, prunes stale bookmarks.
    // Started on radio connect and stopped on disconnect so the tick doesn't
    // fire in an idle app with no radio to prune bookmarks for.
    m_bsExpiryTimer = new QTimer(this);
    m_bsExpiryTimer->setInterval(30000);
    connect(m_bsExpiryTimer, &QTimer::timeout, this, [this]() {
        int minutes = BandStackSettings::instance().autoExpiryMinutes();
        if (minutes <= 0) return;
        if (m_radioModel.serial().isEmpty()) return;
        qint64 maxAge = static_cast<qint64>(minutes) * 60 * 1000;
        int removed = BandStackSettings::instance().removeExpiredEntries(
                    m_radioModel.settingsScope(), maxAge);
        if (removed > 0) {
            m_panStack->bandStackPanel()->loadBookmarks(
                m_radioModel.settingsScope(), m_bandPlanMgr);
        }
    });

    // Band-stack auto-save: single-shot per dwell window.  Reset on every
    // active-slice frequency change and on active-slice change; fires once
    // when the slice has been parked on the same freq long enough.
    m_bsAutoSaveTimer = new QTimer(this);
    m_bsAutoSaveTimer->setSingleShot(true);
    connect(m_bsAutoSaveTimer, &QTimer::timeout, this, [this]() {
        const int dwellSec = BandStackSettings::instance().autoSaveDwellSeconds();
        if (dwellSec <= 0) return;
        if (profileLoadRadioStateWritesHeld()) return;
        if (m_radioModel.serial().isEmpty()) return;
        if (m_radioModel.transmitModel().isTransmitting()) return;
        if (QDateTime::currentMSecsSinceEpoch() < m_bsConnectGraceUntilMs) return;

        auto* slice = activeSlice();
        if (!slice) return;
        const double freqMhz = slice->frequency();

        // Skip if any existing entry is within ±100 Hz on this radio
        // (avoids re-stacking the exact same station after a brief retune).
        auto existing = BandStackSettings::instance().entries(m_radioModel.settingsScope());
        for (const auto& e : existing) {
            if (std::abs(e.frequencyMhz - freqMhz) < 0.0001) return;
        }

        // Per-band cap on auto-saved entries: keep at most 5 in the same
        // band before overwriting the oldest auto-saved entry there.  Manual
        // entries are never displaced — they hold their slot indefinitely.
        constexpr int kMaxAutoPerBand = 5;
        int bandIdx = -1;
        for (int b = 0; b < kBandCount; ++b) {
            if (freqMhz >= kBands[b].lowMhz && freqMhz <= kBands[b].highMhz) {
                bandIdx = b;
                break;
            }
        }
        if (bandIdx >= 0) {
            const double bandLow = kBands[bandIdx].lowMhz;
            const double bandHigh = kBands[bandIdx].highMhz;
            int autoCount = 0;
            int oldestAutoIdx = -1;
            qint64 oldestAutoMs = std::numeric_limits<qint64>::max();
            for (int i = 0; i < existing.size(); ++i) {
                const auto& e = existing[i];
                if (!e.autoSaved) continue;
                if (e.frequencyMhz < bandLow || e.frequencyMhz > bandHigh) continue;
                ++autoCount;
                if (e.createdAtMs > 0 && e.createdAtMs < oldestAutoMs) {
                    oldestAutoMs = e.createdAtMs;
                    oldestAutoIdx = i;
                }
            }
            if (autoCount >= kMaxAutoPerBand && oldestAutoIdx >= 0) {
                BandStackSettings::instance().removeEntry(
                    m_radioModel.settingsScope(), oldestAutoIdx);
            }
        }

        BandStackEntry entry;
        entry.autoSaved = true;
        entry.frequencyMhz = freqMhz;
        entry.mode = slice->mode();
        entry.filterLow = slice->filterLow();
        entry.filterHigh = slice->filterHigh();
        entry.rxAntenna = slice->rxAntenna();
        entry.txAntenna = slice->txAntenna();
        entry.agcMode = slice->agcMode();
        entry.agcThreshold = slice->agcThreshold();
        entry.audioGain = static_cast<int>(slice->audioGain());
        entry.nbOn = slice->nbOn();
        entry.nbLevel = slice->nbLevel();
        entry.nrOn = slice->nrOn();
        entry.nrLevel = slice->nrLevel();
        entry.createdAtMs = QDateTime::currentMSecsSinceEpoch();
        if (auto* pan = m_radioModel.activePanadapter()) {
            entry.wnbOn = pan->wnbActive();
            entry.wnbLevel = pan->wnbLevel();
        }
        captureBandStackView(slice, entry);   // build 269
        // Build 452: the common recall snapshot (empty on a Flex).
        entry.recallJson = RecallSnapshot::toText(RecallSnapshot::capture(m_radioModel, slice));
        BandStackSettings::instance().addEntry(m_radioModel.settingsScope(), entry);
        m_panStack->bandStackPanel()->loadBookmarks(
            m_radioModel.settingsScope(), m_bandPlanMgr);
    });
    refreshMemoryBrowsePanel();

    // Sync RadioModel's active pan/wf IDs when PanadapterStack focus changes.
    // This ensures display setting commands (fps, average, black_level, etc.)
    // target the correct pan.
    // Sync RadioModel's active pan ID when PanadapterStack focus changes.
    // This ensures display setting commands (fps, average, black_level, etc.)
    // target the correct pan — activeWfId() derives from activePanadapter()
    // which uses m_activePanId.
    connect(m_panStack, &PanadapterStack::activePanChanged,
            this, [this](const QString& panId) {
        m_radioModel.setActivePanId(panId);

        // Update m_panApplet for the new active pan. setActivePanApplet()
        // re-targets the decoders and refreshes the panels, so visibility
        // follows the active slice (not whichever slice appears first on the
        // newly active pan) and stale docks are cleared on every other pan
        // (#4409).
        if (auto* applet = m_panStack->panadapter(panId))
            setActivePanApplet(applet);
    });
    splitter->setStretchFactor(0, 0);  // CWX panel: fixed width
    splitter->setStretchFactor(1, 0);  // DVK panel: fixed width
    splitter->setStretchFactor(2, 1);  // PanStack: stretch
    splitter->setCollapsible(0, false);
    splitter->setCollapsible(1, false);

    // Right — applet panel (includes S-Meter)
    m_appletPanel = new AppletPanel(splitter);
    splitter->addWidget(m_appletPanel);
    // Build 1056: floating applets belong to the main window, not to the
    // detached applet panel's window (deleted when the panel docks / closes).
    if (ContainerManager* cm = m_appletPanel->containerManager())
        cm->setFloatingOwner(this);
    // Build 405: microphone profiles of the Mic applet -- the AetherTX chain
    // through the engine, and the group of modes from the transmitting
    // receiver (polled: its mode, the receiver that transmits and FDV on it
    // all change in different places).
    if (PhoneCwApplet* mic = m_appletPanel->phoneCwApplet()) {
        mic->captureAetherTx = [this] {
            return m_audio ? ChannelStripPresets::captureTxJson(m_audio) : QJsonObject();
        };
        mic->applyAetherTx = [this](const QJsonObject& tx) {
            if (!m_audio)
                return;
            ChannelStripPresets::applyTxJson(m_audio, tx);
            // ANAN fork build 720 (operator, 25.11: "check that all the newly
            // made modules keep their settings by the profile buttons"). PROC
            // (build 719: its own compressor) and the Aether TX compressor are
            // mutually exclusive. The profile's PROC is applied before this
            // chain (applyMicProfile), so a chain that switches the Aether
            // compressor on would make the mirror switch PROC off. A profile
            // saved before 719 with PROC on always has the Aether compressor
            // on too -- it held PROC's preset then -- so PROC on in the
            // profile means PROC: the Aether compressor goes off here. A
            // profile saved from 719 on never has both on.
            if (hostModulatesTxAudio() && m_radioModel.transmitModel().speechProcessorEnable()) {
                if (ClientComp* comp = m_audio->clientCompTx(); comp && comp->isEnabled()) {
                    comp->setEnabled(false);
                    m_audio->saveClientCompSettings();
                    m_aetherCompLastOn = 0;
                    qInfo() << "Mic profile: PROC on, the Aether TX compressor switched off";
                    if (m_appletPanel && m_appletPanel->clientCompTxApplet())
                        m_appletPanel->clientCompTxApplet()->refreshEnableFromEngine();
                }
            }
            if (m_aetherialStrip)
                m_aetherialStrip->refreshAfterProfile();
        };
        // Build 414: the equalizers. "graphic" -- the EQ applet's state (its
        // own settings schema, EqualizerModel::stateToJson); "rx" -- the
        // receive ClientEq as the AetherRX profiles keep it (its bands 0..7
        // are the EQ applet's RX side, the rest the strip's own).
        // Build 720: since 717 "graphic" is the WDSP equaliser of each side
        // (applyGraphicEqToClientEq publishes it to the backend), the ClientEqs
        // the Aether strip's own; applied after them, an applet EQ that is on
        // switches the Aether EQ of its side off -- a profile saved before 717
        // (both on, kept in step then) comes back as the applet EQ.
        // ANAN fork build 999 (operator, 06.12: "keep only what concerns the
        // transmitter; the receive things go to the AeRX profiles"), build
        // 1000: the RZ3QS branch only. There the EQ applet's transmit side
        // only, "graphicTx"; a profile saved otherwise ("graphic", "rx")
        // gives its transmit side, the receive parts are left alone.
        mic->captureEq = [this] {
            QJsonObject o;
            if (aeRz3qsBranch()) {
                const EqualizerModel::State s = m_radioModel.equalizerModel().state();
                QJsonObject g;
                g[QStringLiteral("enabled")] = s.txEnabled;
                QJsonArray bands;
                for (int v : s.txBands)
                    bands.append(v);
                g[QStringLiteral("bands")] = bands;
                o[QStringLiteral("graphicTx")] = g;
                return o;
            }
            QJsonObject graphic;
            EqualizerModel::stateToJson(m_radioModel.equalizerModel().state(), graphic);
            o[QStringLiteral("graphic")] = graphic;
            if (m_audio) {
                const QJsonObject rx = ChannelStripPresets::captureRxJson(m_audio);
                if (rx.value(QStringLiteral("eq")).isObject())
                    o[QStringLiteral("rx")] = rx.value(QStringLiteral("eq"));
            }
            return o;
        };
        mic->applyEq = [this](const QJsonObject& o) {
            auto& model = m_radioModel.equalizerModel();
            if (aeRz3qsBranch()) {
                EqualizerModel::State s = model.state();
                bool have = false;
                if (o.value(QStringLiteral("graphicTx")).isObject()) {
                    const QJsonObject g = o.value(QStringLiteral("graphicTx")).toObject();
                    s.txEnabled = g.value(QStringLiteral("enabled")).toBool(s.txEnabled);
                    const QJsonArray bands = g.value(QStringLiteral("bands")).toArray();
                    for (int i = 0; i < EqualizerModel::BandCount && i < bands.size(); ++i)
                        s.txBands[static_cast<size_t>(i)] =
                            bands.at(i).toInt(s.txBands[static_cast<size_t>(i)]);
                    have = true;
                } else if (o.value(QStringLiteral("graphic")).isObject()) {
                    const EqualizerModel::State old =
                        EqualizerModel::stateFromJson(o.value(QStringLiteral("graphic")).toObject());
                    s.txEnabled = old.txEnabled;
                    s.txBands = old.txBands;
                    have = true;
                }
                if (have) {
                    // The transmit side is pushed to its ClientEq, which the
                    // AetherTX chain applied just before may have rewritten.
                    model.restoreState(s);
                    applyGraphicEqToClientEq(true);
                    if (m_radioModel.isConnected() && hostModulatesTxAudio() && !m_graphicEqFromRadio)
                        EqualizerModel::savePersistedState(s);
                }
                if (m_aetherialStrip)
                    m_aetherialStrip->refreshAfterProfile();
                return;
            }
            if (m_audio && o.value(QStringLiteral("rx")).isObject()) {
                QJsonObject rx;
                rx[QStringLiteral("eq")] = o.value(QStringLiteral("rx"));
                ChannelStripPresets::applyRxJson(m_audio, rx);   // persists the RX EQ
            }
            if (o.value(QStringLiteral("graphic")).isObject()) {
                const EqualizerModel::State s =
                    EqualizerModel::stateFromJson(o.value(QStringLiteral("graphic")).toObject());
                // restoreState is silent towards the radio and emits only for a
                // side that changed; both sides are pushed to the ClientEqs
                // anyway, since the RX and TX EQs above may have rewritten
                // their bands 0..7.
                model.restoreState(s);
                applyGraphicEqToClientEq(true);
                applyGraphicEqToClientEq(false);
                if (m_radioModel.isConnected() && hostModulatesTxAudio() && !m_graphicEqFromRadio)
                    EqualizerModel::savePersistedState(s);
            }
            if (m_aetherialStrip)
                m_aetherialStrip->refreshAfterProfile();
        };
        // Build 999: AeT1..AeT4 of the bottom bar show these profiles (in the
        // RZ3QS branch; aeDspPresetSyncButtons decides). Build 1000: the old
        // AeT slots are no longer dropped -- outside the branch they are AeT.
        mic->profilesChanged = [this] { aeDspPresetSyncButtons(); };
        auto* groupTimer = new QTimer(this);
        groupTimer->setInterval(300);
        connect(groupTimer, &QTimer::timeout, this, [this] {
            PhoneCwApplet* applet = m_appletPanel ? m_appletPanel->phoneCwApplet() : nullptr;
            if (!applet || !m_radioModel.isConnected())
                return;
            QString group;
            if (const SliceModel* tx = m_radioModel.txSlice()) {
                const QString mode = tx->mode().toUpper();
                bool fdvOnTx = false;
#ifdef HAVE_RADE
                fdvOnTx = m_radeSliceId >= 0 && m_radeSliceId == tx->sliceId();
#endif
                if (fdvOnTx)
                    group = QStringLiteral("FDV");
                else if (mode == QLatin1String("USB") || mode == QLatin1String("LSB"))
                    group = QStringLiteral("SSB");
                else if (mode == QLatin1String("AM") || mode == QLatin1String("SAM"))
                    group = QStringLiteral("AM");
                else if (mode == QLatin1String("FM") || mode == QLatin1String("NFM")
                         || mode == QLatin1String("DFM"))
                    group = QStringLiteral("FM");
            }
            applet->setMicProfileGroup(group);
        });
        groupTimer->start();
    }
#if defined(HAVE_RADE) && defined(HAVE_WEBSOCKETS)
    // Build 396: the FDV applet's "Reporter" button.
    if (auto* fdvApplet = m_appletPanel->radeApplet())
        connect(fdvApplet, &RadeApplet::reporterRequested, this, &MainWindow::toggleFreeDvReporter);
    // Build 400: "Visible" = this station shown on FreeDV Reporter (the
    // setting FreeDvAutoReport).
    if (auto* fdvApplet = m_appletPanel->radeApplet()) {
        connect(fdvApplet, &RadeApplet::visibleToggled, this, &MainWindow::setFreeDvVisible);
        fdvApplet->setVisibleChecked(
            AppSettings::instance().value("FreeDvAutoReport", "False").toString() == "True");
    }
#endif
    // ANAN-100D port: the CW applet (radio keyer). Its speed is the app's CW
    // speed both ways (MicronSDR: the keyer speed is also the CW message
    // speed).
    // ANAN fork build 858: the band selection applet -- a click changes band
    // as the panadapter's band buttons do, on the active receiver's pan; the
    // lit button follows the active receiver.
    if (auto* ba = m_appletPanel->bandApplet()) {
        ba->setFrequencySource([this]() -> double {
            const SliceModel* s = m_radioModel.isConnected() ? activeSlice() : nullptr;
            return s ? s->frequency() : -1.0;
        });
        connect(ba, &BandApplet::bandSelected, this,
                [this](const QString& bandName, double freqMhz, const QString& mode) {
            if (!m_radioModel.isConnected())
                return;
            auto* s = activeSlice();
            if (!s)
                return;
            if (s->isLocked()) {
                s->notifyTuneBlockedByLock();
                return;
            }
            selectBand(s->panId(), bandName, freqMhz, mode);
        });
        connect(ba, &BandApplet::xvtrSetupRequested, this, [this] {
            openRadioSetupPage(QStringLiteral("XVTR"));
        });
    }
    // ANAN fork build 864: a detached flag's applet closed -- the flag back on
    // its panadapter.
    connect(m_appletPanel, &AppletPanel::detachedFlagClosed, this,
            [this](int sliceId) { reattachFlag(sliceId); });

    // ANAN fork build 870: the zoom group's corner (Appearance > Panadapter).
    // Build 891: bottom left is no longer offered -- a stored 1 is bottom right.
    {
        const int corner = AppSettings::instance().value(QStringLiteral("PanZoomCorner"), 0).toInt();
        SpectrumWidget::setZoomCorner(corner != 0 ? 2 : 0);
    }
    for (SpectrumWidget* sw : findChildren<SpectrumWidget*>())
        sw->applyZoomCorner();
    // Build 893: the SWR on the S-meter (Appearance > Meters).
    if (m_appletPanel && m_appletPanel->sMeterWidget())
        m_appletPanel->sMeterWidget()->setShowSwrReadout(AppSettings::instance()
            .value(QStringLiteral("SMeterShowSwr"), QStringLiteral("False")).toString()
            == QLatin1String("True"));
    // Build 892: the radio's tab as a simple power button (Appearance > Title Bar).
    RadioTab::setSimplePower(AppSettings::instance()
        .value(QStringLiteral("TitleBarSimplePowerButton"), QStringLiteral("False")).toString()
        == QLatin1String("True"));
    if (m_titleBar && m_titleBar->radioTabBar())
        m_titleBar->radioTabBar()->applySimplePower();
    // Build 891: the slice title at the bottom left (Appearance > Panadapter).
    PanadapterApplet::setSliceOnBottom(AppSettings::instance()
        .value(QStringLiteral("PanSliceOnBottom"), QStringLiteral("False")).toString() == QLatin1String("True"));
    if (m_panStack) {
        for (PanadapterApplet* pa : m_panStack->allApplets())
            pa->relayoutHeader();
    }

    // ANAN fork build 868: Extra Band Applet -- the bottom panel's HAM Bands
    // (build 829) as an applet: 160 ... 6 m and GEN, the band of the active
    // receiver lit, a click changes band as there.
    if (ExtraButtonsApplet* xb = m_appletPanel->extraBandApplet()) {
        struct XBand {
            const char* label;
            const char* band;   // a kBands name, or "GEN"
        };
        static constexpr XBand kXBands[] = {
            {"160", "160m"}, {"80", "80m"}, {"60", "60m"}, {"40", "40m"},
            {"30", "30m"}, {"20", "20m"}, {"17", "17m"}, {"15", "15m"},
            {"12", "12m"}, {"10", "10m"}, {"6", "6m"}, {"GEN", "GEN"},
        };
        const QVector<QPushButton*>& bs = xb->buttons();
        for (int i = 0; i < bs.size() && i < int(sizeof(kXBands) / sizeof(kXBands[0])); ++i) {
            const BandDef* bd = &kGenBand;
            for (const BandDef& b : kBands)
                if (std::strcmp(b.name, kXBands[i].band) == 0)
                    bd = &b;
            const QString bandName = QString::fromLatin1(bd->name);
            const double freq = bd->defaultFreqMhz;
            const QString mode = QString::fromLatin1(bd->defaultMode);
            QPushButton* b = bs[i];
            b->setText(QString::fromLatin1(kXBands[i].label));
            b->setAccessibleName(bandName == QLatin1String("GEN") ? QStringLiteral("General coverage")
                                                                  : bandName);
            b->setToolTip(bandName == QLatin1String("GEN") ? QStringLiteral("GEN -- general coverage")
                                                           : QStringLiteral("%1 band").arg(bandName));
            b->setProperty("hamBandLow", bd->lowMhz);
            b->setProperty("hamBandHigh", bd->highMhz);
            connect(b, &QPushButton::clicked, this, [this, b, bandName, freq, mode] {
                {
                    const QSignalBlocker blocker(b);   // lit by the poll, not the click
                    b->setChecked(!b->isChecked());
                }
                if (!m_radioModel.isConnected())
                    return;
                auto* s = activeSlice();
                if (!s)
                    return;
                if (s->isLocked()) {
                    s->notifyTuneBlockedByLock();
                    return;
                }
                selectBand(s->panId(), bandName, freq, mode);
            });
        }
        auto* xbTimer = new QTimer(xb);
        xbTimer->setInterval(250);
        connect(xbTimer, &QTimer::timeout, xb, [this, xb] {
            if (!xb->isVisible())
                return;
            const QVector<QPushButton*>& buttons = xb->buttons();
            const SliceModel* s = m_radioModel.isConnected() ? activeSlice() : nullptr;
            const double mhz = s ? s->frequency() : -1.0;
            QPushButton* gen = buttons.isEmpty() ? nullptr : buttons.last();
            QPushButton* lit = nullptr;
            if (s) {
                for (QPushButton* b : buttons) {
                    if (b != gen && mhz >= b->property("hamBandLow").toDouble()
                        && mhz <= b->property("hamBandHigh").toDouble())
                        lit = b;
                }
                if (!lit)
                    lit = gen;
            }
            for (QPushButton* b : buttons) {
                if (b->isChecked() != (b == lit)) {
                    const QSignalBlocker blocker(b);
                    b->setChecked(b == lit);
                }
            }
        });
        xbTimer->start();
    }

    // Build 868: Extra Mode Applet -- the bottom panel's Modes (build 843):
    // a mirror of the active receiver's flag mode buttons, a click is a click
    // on that flag button.
    if (ExtraButtonsApplet* xm = m_appletPanel->extraModeApplet()) {
        auto flagButton = [this](int slot) -> QPushButton* {
            SliceModel* s = m_radioModel.isConnected() ? activeSlice() : nullptr;
            SpectrumWidget* sw = s ? spectrumForSlice(s) : nullptr;
            VfoWidget* v = sw ? sw->vfoWidget(s->sliceId()) : nullptr;
            return v ? v->findChild<QPushButton*>(QStringLiteral("vfoQuickMode%1").arg(slot)) : nullptr;
        };
        auto syncModes = [xm, flagButton] {
            if (!xm->isVisible())
                return;
            const QVector<QPushButton*>& buttons = xm->buttons();
            for (int i = 0; i < buttons.size(); ++i) {
                QPushButton* b = buttons[i];
                QPushButton* f = flagButton(i);
                const QString text = f ? f->text() : QStringLiteral("-");
                if (b->text() != text)
                    b->setText(text);
                const bool on = f && f->isChecked();
                if (b->isChecked() != on) {
                    const QSignalBlocker blocker(b);
                    b->setChecked(on);
                }
                const bool enabled = f && f->isEnabled();
                if (b->isEnabled() != enabled)
                    b->setEnabled(enabled);
                const QString tip = f ? f->toolTip() : QString();
                if (b->toolTip() != tip)
                    b->setToolTip(tip);
            }
        };
        const QVector<QPushButton*>& ms = xm->buttons();
        for (int i = 0; i < ms.size(); ++i) {
            QPushButton* b = ms[i];
            connect(b, &QPushButton::clicked, this, [b, i, flagButton, syncModes] {
                {
                    const QSignalBlocker blocker(b);   // lit as the flag button
                    b->setChecked(!b->isChecked());
                }
                if (QPushButton* f = flagButton(i))
                    f->click();
                syncModes();
            });
        }
        auto* xmTimer = new QTimer(xm);
        xmTimer->setInterval(250);
        connect(xmTimer, &QTimer::timeout, xm, syncModes);
        xmTimer->start();
    }
    if (auto* cw = m_appletPanel->cwApplet()) {
        connect(cw, &CwApplet::keyerSpeedChanged, this, [this](int wpm) {
            if (m_radioModel.transmitModel().cwSpeed() != wpm)
                m_radioModel.transmitModel().setCwSpeed(wpm);
        });
        connect(&m_radioModel.transmitModel(), &TransmitModel::cwSpeedChanged, cw,
                [cw](int wpm) {
            if (wpm >= 10 && wpm <= 63 && cw->keyerSpeed() != wpm)
                cw->setKeyerSpeed(wpm);
        });
        // ANAN fork build 1014 (operator, 07.12: "the CW offset must be taken
        // from the Side tone -> Frequency slider and applied at once in
        // receive"): the slider is the receive CW pitch. Moved -> at once to
        // TransmitModel, which hands it to the backend (every CW receiver's
        // BFO and filter); from the start too. Hl2Backend keeps the pitch to
        // the slider afterwards (ananPushCwKeyer).
        connect(cw, &CwApplet::sideToneFreqChanged, this, [this](int hz) {
            if (m_radioModel.transmitModel().cwPitch() != hz)
                m_radioModel.transmitModel().setCwPitch(hz);
        });
        if (m_radioModel.transmitModel().cwPitch() != cw->sideToneFreq())
            m_radioModel.transmitModel().setCwPitch(cw->sideToneFreq());
    }
    // ANAN-100D port: PureSignal tile; 2 TONE keys through the TX tile's MOX.
    if (auto* ps = m_appletPanel->psApplet()) {
        ps->setRadioModel(&m_radioModel);
        ps->setMoxFunction([this](bool on) {
            if (m_appletPanel && m_appletPanel->txApplet())
                m_appletPanel->txApplet()->setMoxFromTool(on);
        });
    }
    // ANAN fork build 1230: the FM applet -- the 1750 Hz burst keys through
    // the TX tile's MOX; REV moves the transmitting receiver.
    if (auto* fm = m_appletPanel->fmApplet()) {
        fm->setRadioModel(&m_radioModel);
        fm->setMoxFunction([this](bool on) {
            if (m_appletPanel && m_appletPanel->txApplet())
                m_appletPanel->txApplet()->setMoxFromTool(on);
        });
        fm->setRetuneFunction([this](double deltaHz) {
            SliceModel* s = m_radioModel.txSlice();
            if (!s)
                s = activeSlice();
            if (s)
                s->setFrequency(s->frequency() + deltaHz / 1e6);
        });
    }
    // ANAN fork build 1240: the REC applet drives the local voice keyer
    // (records the transmit audio after the voice chain, plays it on the air).
    if (auto* rec = m_appletPanel->recApplet()) {
        rec->setRadioModel(&m_radioModel);
        if (m_voiceKeyer)
            rec->setKeyer(m_voiceKeyer->localKeyer());
    }
    splitter->setStretchFactor(3, 0);
    splitter->setCollapsible(3, false);

    // Restore floating-container state from the previous session.
    // Called synchronously here, before the event loop starts, so that legacy
    // float migration singleShot(0) timers posted inside AppletPanel::makeEntry()
    // cannot call saveState() and overwrite ContainerTree before we read it.
    if (m_appletPanel && m_appletPanel->containerManager())
        m_appletPanel->containerManager()->restoreState();

    // Set initial splitter sizes: CWX=0, DVK=0 (both hidden), center=stretch, right=310
    const int centerWidth = qMax(400, width() - 310);
    splitter->setSizes({0, 0, centerWidth, 310});

    // Restore applet panel visibility
    if (AppSettings::instance().value("AppletPanelVisible", "True").toString() != "True")
        m_appletPanel->hide();

    // Restore applet panel dock side ("AppletPanelDockedLeft" — defaults right).
    {
        const bool dockedLeft =
            AppSettings::instance().value("AppletPanelDockedLeft", "False").toString() == "True";
        if (dockedLeft)
            setAppletPanelDockedLeft(true);
        else if (m_titleBar)
            m_titleBar->setAppletDockState(m_appletPanel->isVisible(), false);
    }
    // ANAN fork build 894: two side panels, if chosen last time (after the
    // first layout, as the floating restore).
    updateDualTitleBar();
    if (dualPanelsAllowed()
        && AppSettings::instance().value(QStringLiteral("AppletPanelDual"),
                                         QStringLiteral("False")).toString() == QLatin1String("True")
        && AppSettings::instance().value(QStringLiteral("AppletPanelFloating"),
                                         QStringLiteral("False")).toString() != QLatin1String("True")) {
        QTimer::singleShot(0, this, [this]() { setDualPanels(true, false); });
    }

    // ── Status bar (SmartSDR-style, double height) ─────────────────────
    statusBar()->setFixedHeight(46);
    statusBar()->setSizeGripEnabled(false);
    // Bottom-right resize grip — direct child of MainWindow (not parented
    // into the status bar, whose stylesheet was suppressing the grip's
    // dotted texture).  Position is maintained in resizeEvent.
    m_sizeGrip = new QSizeGrip(this);
    m_sizeGrip->setFixedSize(16, 16);
    m_sizeGrip->raise();
    m_sizeGrip->setVisible(
        AppSettings::instance().value("FramelessWindow", "True").toString() == "True");
    AetherSDR::ThemeManager::instance().applyStyleSheet(statusBar(), "QStatusBar { background: {{color.background.0}}; border-top: 1px solid {{color.background.1}}; }"
        "QStatusBar::item { border: none; }"
        "QLabel { background: transparent; }");

    const QString valStyle  = "QLabel { color: #8aa8c0; font-size: 21px; }";
    const QString sepStyle  = "QLabel { color: #304050; font-size: 21px; }";
    const QString greyInd   = "QLabel { color: #404858; font-weight: bold; font-size: 21px; }";
    const QString greenInd  = "QLabel { color: #00e060; font-weight: bold; font-size: 21px; }";
    const QString redInd    = "QLabel { color: #e04040; font-weight: bold; font-size: 21px; }";
    const QString greyIndLg = "QLabel { color: #404858; font-weight: bold; font-size: 24px; }";
    const QString greenIndLg= "QLabel { color: #00e060; font-weight: bold; font-size: 24px; }";
    // Tab, Return/Enter and the accessible Press action reach the same action
    // as a click (#6257, docs/a11y.md interactive-QLabel rule). On/off
    // indicators are checkable, so their state is not colour alone.
    const auto keyboardOperable = [this](QWidget* indicator, bool onOff = false) {
        StatusIndicator* helper = StatusIndicator::attach(indicator);
        helper->setCheckable(onOff);
        connect(helper, &StatusIndicator::activated, this,
                [this, indicator] { activateStatusIndicator(indicator); });
    };

    // Use a container with HBoxLayout for 3-section layout:
    // [left items] → stretch → [STATION centered] → stretch → [right items]
    m_statusBarContainer = new QWidget(this);
    auto* hbox = new QHBoxLayout(m_statusBarContainer);
    hbox->setContentsMargins(6, 0, 6, 0);
    hbox->setSpacing(6);

    auto addSep = [&]() -> QLabel* {
        auto* sep = new QLabel(" · ");
        sep->setStyleSheet(sepStyle);
        hbox->addWidget(sep);
        return sep;
    };

    // ANAN fork build 823 (operator, 27.11): the Bottom Panel elements (View >
    // Appearance > Bottom Panel). Each is a unit -- its own separator, then
    // its widgets -- in one of two groups: the left one (antennas, TX, ATT,
    // AeRX / AeTX) after the band stack icon, the right one (CPU, UTC) at the
    // right end. An element switched on goes to the end of the left group /
    // the start of the right one; the order is kept (AppSettings
    // "BottomPanelLeftOrder" / "BottomPanelRightOrder") and restored at start.
    // MainWindow::applyBottomPanelLayout sets order, visibility, separators.
    m_bottomLeftGroup = new QWidget(m_statusBarContainer);
    m_bottomLeftGroup->setObjectName(QStringLiteral("bottomLeftGroup"));
    m_bottomRightGroup = new QWidget(m_statusBarContainer);
    m_bottomRightGroup->setObjectName(QStringLiteral("bottomRightGroup"));
    // Build 832: left elements that do not fit left of the centred station
    // name stand here, just right of it -- placed by hand, not in the bar's
    // layout (layoutBottomCenter).
    m_bottomOverflowGroup = new QWidget(m_statusBarContainer);
    m_bottomOverflowGroup->setObjectName(QStringLiteral("bottomOverflowGroup"));
    m_bottomOverflowGroup->hide();
    for (QWidget* g : {m_bottomLeftGroup, m_bottomRightGroup, m_bottomOverflowGroup}) {
        auto* gl = new QHBoxLayout(g);
        gl->setContentsMargins(0, 0, 0, 0);
        gl->setSpacing(6);
    }
    // Build 827 (operator, 27.11: "the last element on the left must end with
    // a separator, as the right one starts with one"): a separator after the
    // left group's units (they are reordered in front of it), shown while any
    // of them is.
    {
        auto* endSep = new QLabel(QStringLiteral(" · "), m_bottomLeftGroup);
        endSep->setObjectName(QStringLiteral("bottomLeftEndSep"));
        endSep->setStyleSheet(sepStyle);
        m_bottomLeftGroup->layout()->addWidget(endSep);
        // Build 848 (operator, 27.11: "the time on the right still has no
        // separator on its right"): the right group ends with one as well --
        // it stays after the units, which take indices 0..n-1.
        auto* rightEndSep = new QLabel(QStringLiteral(" · "), m_bottomRightGroup);
        rightEndSep->setObjectName(QStringLiteral("bottomRightEndSep"));
        rightEndSep->setStyleSheet(sepStyle);
        m_bottomRightGroup->layout()->addWidget(rightEndSep);
        // Build 847: the elements past the station name end with one too.
        auto* overEndSep = new QLabel(QStringLiteral(" · "), m_bottomOverflowGroup);
        overEndSep->setObjectName(QStringLiteral("bottomOverflowEndSep"));
        overEndSep->setStyleSheet(sepStyle);
        m_bottomOverflowGroup->layout()->addWidget(overEndSep);
    }
    auto makeBottomUnit = [sepStyle](QWidget* group, const char* id) -> QHBoxLayout* {
        auto* unit = new QWidget(group);
        unit->setObjectName(QStringLiteral("bottomUnit_") + QLatin1String(id));
        auto* lay = new QHBoxLayout(unit);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(6);
        auto* sep = new QLabel(QStringLiteral(" · "), unit);
        sep->setObjectName(QStringLiteral("bottomSep"));
        sep->setStyleSheet(sepStyle);
        lay->addWidget(sep);
        group->layout()->addWidget(unit);
        return lay;
    };

    // Automation indicator chip — visible ONLY when the agent automation bridge
    // is active (AETHER_AUTOMATION). Uses the canonical AppSettings automation
    // agent name so the chip and tooltip match the identity announced to the
    // radio. Legacy environment names are resolved by AppSettings. (#3646)
    // Kept deliberately separate from the station-nickname label so it never
    // fights radio status updates.
    if (qEnvironmentVariableIsSet("AETHER_AUTOMATION")) {
        const QString agent = AppSettings::instance().automationAgentName();
        m_automationChip = new QLabel(QStringLiteral("\U0001F916 ") + agent);
        m_automationChip->setObjectName(QStringLiteral("automationChip"));
        m_automationChip->setAccessibleName(
            QStringLiteral("Agent automation bridge active: %1").arg(agent));
        m_automationChip->setStyleSheet(
            "QLabel { color: #0b0e12; background: #f0a000; font-weight: bold;"
            " font-size: 18px; border-radius: 4px; padding: 2px 10px; }");
        m_automationChip->setToolTip(
            QStringLiteral("Agent automation bridge active — other MultiFlex stations see this client as \"%1\"")
                .arg(agent));
        hbox->addWidget(m_automationChip);
        addSep();
    }

    // Hidden connection state label (used by connect/disconnect logic)
    m_connStatusLabel = new QLabel("", this);
    m_connStatusLabel->hide();

    // ── Left section ─────────────────────────────────────────────────────
    // ANAN-100D port (operator, 31.10): +PAN and the TNF/CWX/ASR/DVK/FDX
    // indicators are gone from the status bar (the band-stack dots stay,
    // and so does the radio name after them). Built
    // (the rest of MainWindow addresses them) inside a hidden holder.
    auto* ananHiddenLeft = new QWidget(m_statusBarContainer);
    ananHiddenLeft->hide();
    auto* ananHiddenBox = new QHBoxLayout(ananHiddenLeft);
    // +PAN icon: jagged FFT-spectrum trace with multiple sharp peaks
    // (matching the SSDR visual language) plus a "+" overlay.
    {
        QPixmap pm(36, 28);
        pm.fill(Qt::transparent);
        QPainter pp(&pm);
        pp.setRenderHint(QPainter::Antialiasing);

        const QColor stroke(255, 255, 255, 210);

        // Polyline: noise floor at y=22, multiple peaks of varying height,
        // with extra detail between peaks for the "real FFT" texture.
        pp.setPen(QPen(stroke, 1.6));
        const QPointF pts[] = {
            { 0, 22}, { 1, 21}, { 2, 22}, { 3, 19}, { 4, 22},   // floor + small peak
            { 5, 21}, { 6, 18}, { 7, 12}, { 8, 17}, { 9, 22},   // tall peak
            {10, 21}, {11, 22}, {12, 16}, {13, 22},             // medium peak
            {14, 21}, {15, 19}, {16, 22},                       // ripple
            {17, 20}, {18, 12}, {19,  4}, {20, 11}, {21, 21},   // tallest peak
            {22, 22}, {23, 21}, {24, 17}, {25, 22},             // medium peak
            {26, 21}, {27, 22}, {28, 18}, {29, 22}, {30, 22}    // small peak + floor
        };
        pp.drawPolyline(pts, sizeof(pts) / sizeof(pts[0]));

        // "+" sign in upper-right.
        pp.setPen(QPen(stroke, 2.2));
        pp.drawLine(30, 4, 30, 14);   // vertical
        pp.drawLine(25, 9, 35, 9);    // horizontal
        pp.end();
        // Band stack toggle: 3 vertically stacked circles
        {
            m_bandStackIndicator = new QLabel;
            m_bandStackIndicator->setPixmap(buildBandStackIndicatorPixmap(false));
            m_bandStackIndicator->setCursor(Qt::PointingHandCursor);
            m_bandStackIndicator->setToolTip("Open band stack panel");
            m_bandStackIndicator->setAccessibleName(QStringLiteral("Band stack panel"));
            m_bandStackIndicator->installEventFilter(this);
            keyboardOperable(m_bandStackIndicator, true);
            hbox->addWidget(m_bandStackIndicator);   // kept (operator, 31.10)
        }

        

        auto* addPanBtn = new QLabel;
        addPanBtn->setObjectName("addPanadapterButton");
        addPanBtn->setAccessibleName("Add Panadapter");
        addPanBtn->setPixmap(pm);
        addPanBtn->setCursor(Qt::PointingHandCursor);
        addPanBtn->setToolTip("Add Panadapter");
        addPanBtn->installEventFilter(this);
        keyboardOperable(addPanBtn);
        ananHiddenBox->addWidget(addPanBtn);
        m_addPanLabel = addPanBtn;
    }

    

    m_tnfIndicator = new QLabel("TNF");
    m_tnfIndicator->setStyleSheet(greyIndLg);
    m_tnfIndicator->setCursor(Qt::PointingHandCursor);
    m_tnfIndicator->setToolTip(buildTnfTooltip(m_radioModel.tnfModel()));
    m_tnfIndicator->setAccessibleName(QStringLiteral("Tracking notch filters"));
    m_tnfIndicator->installEventFilter(this);
    keyboardOperable(m_tnfIndicator, true);
    ananHiddenBox->addWidget(m_tnfIndicator);
    auto updateTnfTooltip = [this]() {
        if (m_tnfIndicator) {
            m_tnfIndicator->setToolTip(buildTnfTooltip(m_radioModel.tnfModel()));
        }
    };
    connect(&m_radioModel.tnfModel(), &TnfModel::tnfChanged,
            this, [updateTnfTooltip](int) { updateTnfTooltip(); });
    connect(&m_radioModel.tnfModel(), &TnfModel::tnfRemoved,
            this, [updateTnfTooltip](int) { updateTnfTooltip(); });

    m_cwxIndicator = new QLabel("CWX");
    m_cwxIndicator->setStyleSheet(greyIndLg);
    m_cwxIndicator->setCursor(Qt::PointingHandCursor);
    m_cwxIndicator->setToolTip("CW Keyer — click to toggle");
    m_cwxIndicator->setAccessibleName(QStringLiteral("CW keyer"));
    m_cwxIndicator->installEventFilter(this);
    keyboardOperable(m_cwxIndicator, true);
    ananHiddenBox->addWidget(m_cwxIndicator);

#ifdef AETHER_ASR_ENABLED
    m_asrIndicator = new QLabel("ASR");
    m_asrIndicator->setStyleSheet(greyIndLg);
    m_asrIndicator->setCursor(Qt::PointingHandCursor);
    m_asrIndicator->setToolTip("Speech-to-text (Copy Assist) — click to toggle");
    m_asrIndicator->setAccessibleName(QStringLiteral("Speech-to-text (Copy Assist)"));
    m_asrIndicator->installEventFilter(this);
    keyboardOperable(m_asrIndicator, true);
    ananHiddenBox->addWidget(m_asrIndicator);
#endif

    m_dvkIndicator = new QLabel("DVK");
    m_dvkIndicator->setObjectName(QStringLiteral("dvkIndicator"));
    m_dvkIndicator->setAccessibleName(QStringLiteral("Digital Voice Keyer"));
    m_dvkIndicator->setStyleSheet(greyIndLg);
    m_dvkIndicator->setCursor(Qt::PointingHandCursor);
    m_dvkIndicator->setToolTip(dvkIndicatorTooltip(DvkIndicatorBlocker::None));
    m_dvkIndicator->setAccessibleDescription(dvkIndicatorTooltip(DvkIndicatorBlocker::None));
    m_dvkIndicator->installEventFilter(this);
    keyboardOperable(m_dvkIndicator, true);
    ananHiddenBox->addWidget(m_dvkIndicator);

    m_fdxIndicator = new QLabel("FDX");
    m_fdxIndicator->setStyleSheet(greyIndLg);
    m_fdxIndicator->setCursor(Qt::PointingHandCursor);
    m_fdxIndicator->setToolTip("Full Duplex — RX stays active during TX (click to toggle)");
    m_fdxIndicator->setAccessibleName(QStringLiteral("Full duplex"));
    m_fdxIndicator->installEventFilter(this);
    keyboardOperable(m_fdxIndicator, true);
    ananHiddenBox->addWidget(m_fdxIndicator);


    // Manufacturer (top) + radio model (middle) + version (bottom) stacked.
    //
    // THREE SLOTS, NEVER THREE ROWS. The status bar is a fixed 46 px and a 12 px
    // label needs ~16, so a third visible row does not fit — which is fine,
    // because no radio fills all three. A Flex's model string carries its own
    // brand ("FLEX-8400M"), so the make row is hidden and the stack reads
    // model + version exactly as before; an Icom reports "IC-705" and no
    // firmware version at all, so it reads make + model. Each label is hidden
    // when it has nothing to say, so the stack is always two rows tall.
    auto* radioStack = new QWidget;
    auto* radioVbox = new QVBoxLayout(radioStack);
    radioVbox->setContentsMargins(0, 0, 0, 0);
    radioVbox->setSpacing(0);
    radioVbox->setAlignment(Qt::AlignVCenter);
    m_radioMakeLabel = new QLabel("");
    applyStatusBarCompactLabelStyle(m_radioMakeLabel, QStringLiteral("{{color.text.secondary}}"));
    m_radioMakeLabel->setAlignment(Qt::AlignCenter);
    m_radioMakeLabel->setVisible(false);
    radioVbox->addWidget(m_radioMakeLabel);
    m_radioInfoLabel = new QLabel("");
    applyStatusBarCompactLabelStyle(m_radioInfoLabel, QStringLiteral("{{color.text.secondary}}"));
    m_radioInfoLabel->setAlignment(Qt::AlignCenter);
    m_radioVersionLabel = new QLabel("");
    applyStatusBarCompactLabelStyle(m_radioVersionLabel, QStringLiteral("{{color.text.secondary}}"));
    m_radioVersionLabel->setAlignment(Qt::AlignCenter);
    // Only out-of-date firmware is actionable, but the row is wired once here
    // rather than as the verdict changes: openFirmwareUpdate() checks
    // m_radioFirmwareCurrency and does nothing otherwise, and
    // applyFirmwareCurrencyToVersionLabel() drops the tab stop it does not need.
    m_radioVersionLabel->installEventFilter(this);
    keyboardOperable(m_radioVersionLabel);
    radioVbox->addWidget(m_radioInfoLabel);
    radioVbox->addWidget(m_radioVersionLabel);
    // Build 250 (operator, 10.11): no radio type / firmware in the status
    // bar -- kept, hidden, for the code that updates the labels.
    radioStack->setParent(m_statusBarContainer);
    radioStack->hide();

    // ANAN-100D port (operator, 31.10): the antenna in use, after the radio
    // name -- port on top, the operator's name for it below (Radio Setup ->
    // Antennas, "AnanAntName1..3"). RX ANT while receiving, TX ANT while
    // transmitting (shown in red). Polled: the keys are written by the ANT
    // panel and the setup page, neither of which signals the main window.
    hbox->addWidget(m_bottomLeftGroup);   // build 823
    {
        QHBoxLayout* antUnit = makeBottomUnit(m_bottomLeftGroup, "ant");   // build 823
        auto* antStack = new QWidget;
        auto* antBox = new QVBoxLayout(antStack);
        antBox->setContentsMargins(0, 0, 0, 0);
        antBox->setSpacing(0);
        antBox->setAlignment(Qt::AlignVCenter);
        // Build 250 (operator, 10.11): two lines, "RX: ANT1" over "TX: ANT2";
        // the TX line turns red while transmitting. The operator's antenna
        // names are in the tooltip.
        auto* rxLbl = new QLabel(QStringLiteral("RX: ANT1"));
        applyStatusBarCompactLabelStyle(rxLbl, QStringLiteral("{{color.text.secondary}}"));
        rxLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        auto* txLbl = new QLabel(QStringLiteral("TX: ANT1"));
        applyStatusBarCompactLabelStyle(txLbl, QStringLiteral("{{color.text.secondary}}"));
        txLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        antBox->addWidget(rxLbl);
        antBox->addWidget(txLbl);
        antStack->setObjectName(QStringLiteral("ananAntennaStatus"));
        antStack->setAccessibleName(QStringLiteral("Antennas in use"));
        antUnit->addWidget(antStack);
        auto* antTimer = new QTimer(antStack);
        antTimer->setInterval(250);
        auto refresh = [this, rxLbl, txLbl, antStack] {
            auto& st = AppSettings::instance();
            const bool tx = m_radioModel.transmitModel().isTransmitting();
            auto antOf = [&st](const char* key) {
                return std::clamp(st.value(QLatin1String(key), 0).toInt(), 0, 2);
            };
            auto nameOf = [&st](int ant) {
                return st.value(QStringLiteral("AnanAntName%1").arg(ant + 1), QString())
                    .toString().trimmed();
            };
            const int txAnt = antOf("AnanTxAnt");
            // Build 728: the antenna the receivers listen on ("Tx Ant").
            const int rxAnt = anan::AnanUiState::instance().rxOnTxAnt ? txAnt : antOf("AnanRxAnt");
            const QString rxText = QStringLiteral("RX: ANT%1").arg(rxAnt + 1);
            const QString txText = QStringLiteral("TX: ANT%1").arg(txAnt + 1);
            if (rxLbl->text() != rxText)
                rxLbl->setText(rxText);
            if (txLbl->text() != txText)
                txLbl->setText(txText);
            if (antStack->property("ananTx").toBool() != tx) {
                antStack->setProperty("ananTx", tx);
                applyStatusBarCompactLabelStyle(
                    txLbl, tx ? QStringLiteral("#ff5050") : QStringLiteral("{{color.text.secondary}}"));
            }
            auto line = [&nameOf](const QString& what, int ant) {
                const QString name = nameOf(ant);
                return QStringLiteral("%1 antenna: ANT%2%3")
                    .arg(what).arg(ant + 1)
                    .arg(name.isEmpty() ? QString() : QStringLiteral(" - ") + name);
            };
            antStack->setToolTip(line(QStringLiteral("Receive"), rxAnt) + QLatin1Char('\n')
                                 + line(QStringLiteral("Transmit"), txAnt));
        };
        connect(antTimer, &QTimer::timeout, antStack, refresh);
        antTimer->start();
        refresh();

        // ANAN fork build 728 (operator, 25.11: "look how Thetis sets the
        // receive antenna to the transmit one in one click, for quick
        // control; a button on the bottom bar after the antenna indicator, in
        // its style; as in Thetis"). Thetis' chkRxAnt (console.cs
        // UpdateTRXAnt): "Rx Ant" in green when the receive and transmit
        // antennas differ, a click makes the receivers listen on the transmit
        // antenna -- "Tx Ant" in yellow -- and another click goes back; the
        // chosen receive antenna is not changed. With the two the same it is
        // grey and drops back to "Rx Ant".
        //
        // Build 731 (operator, 25.11: the "Rx Ant" text "looks bad and is
        // unclear"; mock-up variant 1 chosen): a right-angle arrow drawn next
        // to the two antenna lines -- out of the TX line, up, and pointing at
        // the RX line ("receive takes the transmit antenna"). Same colours
        // and tooltips as the text had.
        auto* trxBtn = new QLabel;
        trxBtn->setObjectName(QStringLiteral("ananRxOnTxAnt"));
        trxBtn->setAccessibleName(QStringLiteral("Receive on the transmit antenna"));
        trxBtn->setCursor(Qt::PointingHandCursor);
        trxBtn->setContentsMargins(5, 0, 0, 0);
        trxBtn->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        antUnit->addWidget(trxBtn);
        // One line of the antenna indicator is rxLbl's height; the arrow
        // spans both lines, its ends at their centres.
        auto trxIcon = [trxBtn, rxLbl](const QColor& color) {
            const int line = std::max(10, rxLbl->sizeHint().height());
            const qreal s = line / 13.0;
            const int w = qRound(12 * s);
            const int h = 2 * line;
            const qreal dpr = trxBtn->devicePixelRatioF();
            QPixmap pm(QSize(qCeil(w * dpr), qCeil(h * dpr)));
            pm.setDevicePixelRatio(dpr);
            pm.fill(Qt::transparent);
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing);
            const qreal yRx = line * 0.5;
            const qreal yTx = line * 1.5;
            const qreal xr = 9.5 * s;
            QPen pen(color, 1.6 * s);
            pen.setCapStyle(Qt::FlatCap);
            pen.setJoinStyle(Qt::MiterJoin);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            QPainterPath path;
            path.moveTo(1 * s, yTx);
            path.lineTo(xr, yTx);
            path.lineTo(xr, yRx);
            path.lineTo(4 * s, yRx);
            p.drawPath(path);
            QPainterPath head;
            head.moveTo(0.5 * s, yRx);
            head.lineTo(5 * s, yRx - 3.2 * s);
            head.lineTo(5 * s, yRx + 3.2 * s);
            head.closeSubpath();
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawPath(head);
            p.end();
            trxBtn->setPixmap(pm);
            trxBtn->setFixedSize(w + trxBtn->contentsMargins().left(), h);
        };
        struct ClickFilter : QObject {
            std::function<void()> onClick;
            using QObject::QObject;
            bool eventFilter(QObject* o, QEvent* e) override
            {
                if (e->type() == QEvent::MouseButtonRelease
                    && static_cast<QMouseEvent*>(e)->button() == Qt::LeftButton) {
                    if (onClick)
                        onClick();
                    return true;
                }
                return QObject::eventFilter(o, e);
            }
        };
        auto* click = new ClickFilter(trxBtn);
        trxBtn->installEventFilter(click);
        auto trxRefresh = [trxBtn, trxIcon] {
            auto& st = AppSettings::instance();
            const int rxAnt = std::clamp(st.value(QStringLiteral("AnanRxAnt"), 0).toInt(), 0, 2);
            const int txAnt = std::clamp(st.value(QStringLiteral("AnanTxAnt"), 0).toInt(), 0, 2);
            auto& ui = anan::AnanUiState::instance();
            const bool differ = rxAnt != txAnt;
            if (!differ)
                ui.rxOnTxAnt = false;   // Thetis: unchecked when they are the same
            const bool on = ui.rxOnTxAnt;
            const int state = on ? 2 : differ ? 1 : 0;
            // Build 732 (operator, 25.11: "mute the arrow like the other
            // elements of the bar -- nothing on it is coloured on receive";
            // brightness chosen): no Thetis green / yellow. The theme's
            // primary text when on, its secondary text (as "RX: ANT1") when
            // it can be clicked, and that dimmed when the antennas are the same.
            auto& tm = AetherSDR::ThemeManager::instance();
            QColor color = tm.color(state == 2 ? QStringLiteral("color.text.primary")
                                               : QStringLiteral("color.text.secondary"));
            if (state == 0)
                color.setAlphaF(color.alphaF() * 0.35);
            // Redrawn on a colour change (state or theme) or a new scale.
            const QString key = QStringLiteral("%1/%2/%3").arg(color.rgba())
                                    .arg(trxBtn->devicePixelRatioF()).arg(trxBtn->font().pointSizeF());
            if (trxBtn->property("ananTrxIconKey").toString() != key) {
                trxBtn->setProperty("ananTrxIconKey", key);
                trxIcon(color);
            }
            if (trxBtn->property("ananTrxState").toInt() != state + 1) {
                trxBtn->setProperty("ananTrxState", state + 1);
                trxBtn->setToolTip(state == 0
                    ? QStringLiteral("The receive and transmit antennas are the same.")
                    : state == 1
                        ? QStringLiteral("Receiving on ANT%1. Click to receive on the transmit "
                                         "antenna ANT%2.").arg(rxAnt + 1).arg(txAnt + 1)
                        : QStringLiteral("Receiving on the transmit antenna ANT%1. Click to go "
                                         "back to ANT%2.").arg(txAnt + 1).arg(rxAnt + 1));
            }
        };
        click->onClick = [trxRefresh] {
            auto& st = AppSettings::instance();
            const int rxAnt = std::clamp(st.value(QStringLiteral("AnanRxAnt"), 0).toInt(), 0, 2);
            const int txAnt = std::clamp(st.value(QStringLiteral("AnanTxAnt"), 0).toInt(), 0, 2);
            auto& ui = anan::AnanUiState::instance();
            if (rxAnt == txAnt)
                return;
            ui.rxOnTxAnt = !ui.rxOnTxAnt;
            qInfo() << "ANAN: receive on" << (ui.rxOnTxAnt ? "the transmit antenna" : "the receive antenna");
            trxRefresh();
        };
        connect(antTimer, &QTimer::timeout, trxBtn, trxRefresh);
        trxRefresh();
    }

    // ANAN fork build 564 (operator, 21.11: "TX goes where UTC Time is, UTC
    // Time goes where the local time is, the local time is removed"). The TX
    // indicator, after the antennas -- the place of build 255's UTC clock.
    // Build 823: a Bottom Panel unit ("Show TX Button").
    QHBoxLayout* txUnit = makeBottomUnit(m_bottomLeftGroup, "tx");
    m_txIndicator = new QLabel("TX");
    m_txIndicator->setFixedSize(36, 36);
    m_txIndicator->setAlignment(Qt::AlignCenter);
    m_txIndicator->setCursor(Qt::PointingHandCursor);
    // Build 759: a click works as MOX (MainWindow::activateStatusIndicator).
    m_txIndicator->setToolTip("Click: MOX on / off (while transmitting: TX off)");
    m_txIndicator->setAccessibleName("MOX transmit");
    m_txIndicator->setAccessibleDescription("Click to key MOX; while transmitting, click to send key up, PTT off, Tune off, and MOX off.");
    m_txIndicator->installEventFilter(this);
    keyboardOperable(m_txIndicator);
    m_txIndicator->setStyleSheet("QLabel { color: rgba(255,255,255,128); font-weight: bold; font-size: 21px; }");
    txUnit->addWidget(m_txIndicator);
    // Build 828 (operator, 27.11): crossed with red lines while a
    // transmission could not start now, for any reason
    // (RadioModel::transmitBlockedReason); the reason is in the tooltip. Not
    // while transmitting or disconnected. Polled: the reasons (band, mode,
    // FTX, inhibit, transmit permission) have no common signal.
    {
        auto* cross = new TxBlockedCross(m_txIndicator);
        cross->setGeometry(m_txIndicator->rect());
        cross->hide();
        auto* blockTimer = new QTimer(m_txIndicator);
        blockTimer->setInterval(250);
        connect(blockTimer, &QTimer::timeout, m_txIndicator, [this, cross] {
            QString reason;
            if (m_radioModel.isConnected() && !m_radioModel.transmitModel().isTransmitting())
                reason = m_radioModel.transmitBlockedReason();
            const bool blocked = !reason.isEmpty();
            if (cross->geometry() != m_txIndicator->rect())
                cross->setGeometry(m_txIndicator->rect());
            if (cross->isHidden() == blocked) {
                cross->setVisible(blocked);
                if (blocked)
                    cross->raise();
            }
            const QString tip = blocked
                ? QStringLiteral("Transmit is not possible now: %1").arg(reason)
                : QStringLiteral("Click: MOX on / off (while transmitting: TX off)");
            if (m_txIndicator->toolTip() != tip)
                m_txIndicator->setToolTip(tip);
        });
        blockTimer->start();
    }

    // ANAN fork build 612 (operator, 22.11: "make the RZ3QS branch's buttons on
    // the bottom bar muted in colour, as the antenna indicator or the time
    // text are"): the status bar's secondary text colour, no fill, a faint
    // frame; hover brings the text up; on / pressed is a dim accent frame.
    // Build 820: defined here, before the Bottom Panel elements (AeRX / AeTX
    // use it too).
    static const char* const kRz3qsMutedButtonStyle =
        "QPushButton { background: transparent; "
        "border: 1px solid {{color.background.2}}; "
        "border-radius: 3px; color: {{color.text.secondary}}; "
        "font-size: 10px; font-weight: normal; padding: 1px 2px; }"
        "QPushButton:hover { color: {{color.text.primary}}; }"
        "QPushButton:checked { background: transparent; "
        "color: {{color.text.primary}}; "
        "border: 1px solid {{color.accent.dim}}; }"
        "QPushButton:pressed { border: 1px solid {{color.accent.dim}}; }";

    // ── Bottom Panel elements (View > Appearance), left to right ──
    {
        // ANAN fork build 750 (operator, 25.11: "for the RZ3QS branch only, a
        // new element on the bottom bar, after a separator following the
        // antenna indicator: the attenuators' current values, the same text
        // style, two lines -- ATT1 -28 dB over ATT2 -13 dB"). The step
        // attenuation each ADC is set to (AnanUiState::adcAttNowDb, build 751:
        // as last sent to the radio), as a negative dB figure. Shown, with its separator,
        // only while the FreeDV text field reads RZ3QS (as A1 / A2, AeRX /
        // AeTX); a radio with one ADC has only the ATT1 line.
        // Build 819 (operator, 27.11): out of the RZ3QS branch into View >
        // Appearance > Bottom Panel > "Show Attenuators" (off by default;
        // shown only by that box, AppSettings "BottomPanelShowAttenuators").
        // The Bottom Panel elements are added left to right after the TX
        // indicator, each after a separator; this is the first.
        QHBoxLayout* attUnit = makeBottomUnit(m_bottomLeftGroup, "att");   // build 823
        // Build 752 (operator, 25.11: "align the lines by changing the gap
        // between ATTn and the value, so the ends of dB are level"): "ATTn"
        // left, the value right-aligned (the gap between them varies);
        // the value column is as wide as "-31 dB" (so the bar does not shift
        // as the figures change).
        // Build 754 (operator, 25.11: the lines were too far apart -- "the
        // same gap between the lines as the antenna indicator's"): laid out
        // as the antenna indicator, a vertical box of zero spacing centred in
        // the bar; each line a row "ATTn", stretch, the value.
        auto* attStack = new QWidget;
        auto* attBox = new QVBoxLayout(attStack);
        attBox->setContentsMargins(0, 0, 0, 0);
        attBox->setSpacing(0);
        attBox->setAlignment(Qt::AlignVCenter);
        QLabel* attName[2];
        QLabel* attVal[2];
        QWidget* attRow[2];
        for (int i = 0; i < 2; ++i) {
            attName[i] = new QLabel(QStringLiteral("ATT%1").arg(i + 1));
            attVal[i] = new QLabel(QStringLiteral("-- dB"));
            for (QLabel* l : {attName[i], attVal[i]})
                applyStatusBarCompactLabelStyle(l, QStringLiteral("{{color.text.secondary}}"));
            attName[i]->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            attVal[i]->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            attRow[i] = new QWidget;
            auto* row = new QHBoxLayout(attRow[i]);
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(4);
            row->addWidget(attName[i]);
            row->addStretch(1);
            row->addWidget(attVal[i]);
            attBox->addWidget(attRow[i]);
        }
        attStack->setObjectName(QStringLiteral("bottomAttStatus"));
        attStack->setAccessibleName(QStringLiteral("Attenuators"));
        attStack->setToolTip(QStringLiteral("Step attenuators of ADC1 and ADC2"));
        attUnit->addWidget(attStack);
        // Build 823: shown / hidden with its unit (applyBottomPanelLayout).
        auto attRefresh = [attStack, r2 = attRow[1], v1 = attVal[0], v2 = attVal[1]] {
            if (!attStack->isVisible())
                return;
            const auto& ui = anan::AnanUiState::instance();
            // Build 751: what was last sent to the radio, receive or transmit.
            auto text = [&ui](int adc) {
                const int att = ui.adcAttNowDb[adc].load(std::memory_order_relaxed);
                return att < 0 ? QStringLiteral("-- dB") : QStringLiteral("%1 dB").arg(-att);
            };
            if (v1->text() != text(0))
                v1->setText(text(0));
            if (v2->text() != text(1))
                v2->setText(text(1));
            const int valW = v1->fontMetrics().horizontalAdvance(QStringLiteral("-31 dB"));
            for (QLabel* v : {v1, v2})
                if (v->minimumWidth() != valW)
                    v->setMinimumWidth(valW);
            const bool two = ui.numAdcs >= 2;
            if (r2->isHidden() == two)
                r2->setVisible(two);
        };
        // Build 751 (operator, 25.11: "any change of the attenuators must
        // show there at once"): its own 20 ms poll of the values the
        // transport publishes with each packet (labels touched only on a change).
        auto* attTimer = new QTimer(attStack);
        attTimer->setInterval(20);
        connect(attTimer, &QTimer::timeout, attStack, attRefresh);
        attTimer->start();
        attRefresh();
    }

    // ANAN fork build 606 (operator, 21.11): the RZ3QS branch again (see the
    // A1 / A2 buttons above). Right of the station name, "AeRX" and "AeTX",
    // drawn as A1 / A2 but not latching: a click opens / closes AetherRX and
    // AetherTX exactly as the DSP flag's AetherRX / AetherTX buttons do
    // (toggleAetherRxDialog, toggleAetherialStrip). Hidden for everybody else.
    // Build 820 (operator, 27.11): out of the RZ3QS branch into View >
    // Appearance > Bottom Panel > "Fast AeDSP Buttons" (off by default,
    // AppSettings "BottomPanelFastAeDsp"; shown only by that box). A Bottom
    // Panel element: after the last one, behind a separator, left-aligned.
    {
        QHBoxLayout* aeUnit = makeBottomUnit(m_bottomLeftGroup, "ae");   // build 823
        auto* aeBox = new QWidget;
        aeBox->setObjectName(QStringLiteral("bottomAeDspButtons"));
        auto* aeLay = new QHBoxLayout(aeBox);
        aeLay->setContentsMargins(0, 0, 0, 0);
        aeLay->setSpacing(4);
        struct AeButton {
            const char* text;
            const char* objectName;
            const char* tip;
            bool rx;
        };
        static constexpr AeButton kAe[] = {
            {"AeRX", "bottomAeRx", "AeRX -- open AetherRX (the receive chain)", true},
            {"AeTX", "bottomAeTx", "AeTX -- open AetherTX (the transmit chain)", false},
        };
        for (const AeButton& def : kAe) {
            auto* b = new QPushButton(QString::fromLatin1(def.text));
            b->setObjectName(QString::fromLatin1(def.objectName));
            b->setAccessibleName(QString::fromLatin1(def.text));
            b->setToolTip(QString::fromLatin1(def.tip));
            b->setCheckable(false);
            b->setAutoDefault(false);
            b->setFocusPolicy(Qt::NoFocus);
            b->setFixedSize(36, 20);
            AetherSDR::ThemeManager::instance().applyStyleSheet(b, kRz3qsMutedButtonStyle);   // build 612
            if (def.rx)
                connect(b, &QPushButton::clicked, this, [this] { toggleAetherRxDialog(); });
            else
                connect(b, &QPushButton::clicked, this, [this] { toggleAetherialStrip(); });
            aeLay->addWidget(b, 0, Qt::AlignVCenter);
        }
        aeUnit->addWidget(aeBox, 0, Qt::AlignVCenter);
        // Build 823: shown / hidden with its unit (applyBottomPanelLayout).
    }

    // ── Center stretch → STATION → stretch ───────────────────────────────
    // Build 259 (operator, 10.11: "when a message appears at the bottom left
    // everything to the right flies away"): the left stretch is a message
    // label. Its size hint is ignored, so a message neither moves the station
    // name nor anything right of it; a long one is cut at the station box (the
    // whole text is in the tooltip).
    m_statusMessageLabel = new QLabel;
    m_statusMessageLabel->setObjectName(QStringLiteral("statusMessageLabel"));
    m_statusMessageLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_statusMessageLabel->setMinimumWidth(0);
    m_statusMessageLabel->setContentsMargins(10, 0, 10, 0);
    m_statusMessageLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    applyStatusBarCompactLabelStyle(m_statusMessageLabel, QStringLiteral("{{color.text.primary}}"));
    hbox->addWidget(m_statusMessageLabel, 1);

    // ANAN fork build 572 (operator, 21.11): a branch for one user. While the
    // FreeDV text field (FdvState::callsign) reads RZ3QS, two buttons stand
    // left of the station name -- "A1" and "A2", drawn as the RX applet's
    // AGC "A" button. They are the ANT menu's Dith and Rand of ADC1 (keys
    // AnanAdc1Dither / AnanAdc1Random): a click writes the key, which the
    // backend sends and the menu's checkbox shows; a change made in the menu
    // shows here (polled). Hidden for everybody else.
    // Build 824 (operator, 27.11): out of the RZ3QS branch into View >
    // Appearance > Bottom Panel > "Show Dith and Rand buttons" (off by
    // default, AppSettings "BottomPanelShowDithRand"): one element of the
    // left group (a unit, ordered as the others; applyBottomPanelLayout).
    {
        QHBoxLayout* drUnit = makeBottomUnit(m_bottomLeftGroup, "dr");
        auto* drBox = new QWidget;
        drBox->setObjectName(QStringLiteral("bottomDithRandButtons"));
        auto* drLay = new QHBoxLayout(drBox);
        drLay->setContentsMargins(0, 0, 0, 0);
        drLay->setSpacing(4);
        struct Rz3qsButton {
            const char* text;
            const char* key;
            const char* objectName;
            const char* tip;
        };
        static constexpr Rz3qsButton kButtons[] = {
            {"A1", "AnanAdc1Dither", "bottomA1", "A1 -- the ANT menu's Dith (ADC1)"},
            {"A2", "AnanAdc1Random", "bottomA2", "A2 -- the ANT menu's Rand (ADC1)"},
        };
        QList<QPushButton*> buttons;
        for (const Rz3qsButton& def : kButtons) {
            auto* b = new QPushButton(QString::fromLatin1(def.text));
            b->setObjectName(QString::fromLatin1(def.objectName));
            b->setAccessibleName(QString::fromLatin1(def.text));
            b->setToolTip(QString::fromLatin1(def.tip));
            b->setCheckable(true);
            b->setAutoDefault(false);
            b->setFocusPolicy(Qt::NoFocus);
            b->setFixedSize(26, 20);
            // Build 612 (operator, 22.11): muted like the status bar's
            // antenna indicator and time text (color.text.secondary, no
            // fill); "on" is a dim accent frame, not the bright blue.
            AetherSDR::ThemeManager::instance().applyStyleSheet(b, kRz3qsMutedButtonStyle);
            const QString key = QString::fromLatin1(def.key);
            b->setProperty("rz3qsKey", key);
            connect(b, &QPushButton::clicked, this, [key](bool on) {
                auto& st = AppSettings::instance();
                st.setValue(key, on ? QStringLiteral("True") : QStringLiteral("False"));
                st.save();
            });
            drLay->addWidget(b, 0, Qt::AlignVCenter);
            buttons.append(b);
        }
        drUnit->addWidget(drBox, 0, Qt::AlignVCenter);
        auto* rzTimer = new QTimer(drBox);
        rzTimer->setInterval(500);
        // The checked state follows the keys (a change in the ANT menu);
        // shown / hidden with its unit.
        auto refresh = [buttons, drBox] {
            if (!drBox->isVisible())
                return;
            for (QPushButton* b : buttons) {
                const bool on = AppSettings::instance()
                                    .value(b->property("rz3qsKey").toString(), QStringLiteral("False"))
                                    .toString() == QLatin1String("True");
                if (b->isChecked() != on) {
                    const QSignalBlocker blocker(b);
                    b->setChecked(on);
                }
            }
        };
        connect(rzTimer, &QTimer::timeout, drBox, refresh);
        rzTimer->start();
        refresh();
    }

    // ANAN fork build 829 (operator, 27.11): View > Appearance > Bottom Panel
    // > "Show HAM Bands" (off by default, AppSettings
    // "BottomPanelShowHamBands"): a left-group element of 12 small buttons in
    // two rows -- 160 ... 6 m and GEN -- drawn as AeRX / AeTX (smaller). The
    // frame of the band the active receiver is on is lit (GEN when it is on
    // none of them); a click changes band as the panadapter's band buttons
    // and the band shortcuts do (selectBand on the active receiver's pan).
    {
        QHBoxLayout* bandsUnit = makeBottomUnit(m_bottomLeftGroup, "bands");
        auto* bandsBox = new QWidget;
        bandsBox->setObjectName(QStringLiteral("bottomHamBands"));
        auto* grid = new QGridLayout(bandsBox);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(2);
        grid->setVerticalSpacing(2);
        static const char* const kHamBandsButtonStyle =
            "QPushButton { background: transparent; "
            "border: 1px solid {{color.background.2}}; "
            "border-radius: 2px; color: {{color.text.secondary}}; "
            "font-size: 9px; font-weight: normal; padding: 0px; }"
            "QPushButton:hover { color: {{color.text.primary}}; }"
            "QPushButton:checked { background: transparent; "
            "color: {{color.text.primary}}; "
            "border: 1px solid {{color.accent.dim}}; }"
            "QPushButton:pressed { border: 1px solid {{color.accent.dim}}; }";
        struct HamBandButton {
            const char* label;
            const char* band;   // a kBands name, or "GEN"
        };
        static constexpr HamBandButton kHamBands[] = {
            {"160", "160m"}, {"80", "80m"}, {"60", "60m"}, {"40", "40m"},
            {"30", "30m"}, {"20", "20m"}, {"17", "17m"}, {"15", "15m"},
            {"12", "12m"}, {"10", "10m"}, {"6", "6m"}, {"GEN", "GEN"},
        };
        QList<QPushButton*> bandButtons;
        int index = 0;
        for (const HamBandButton& def : kHamBands) {
            const BandDef* bd = &kGenBand;
            for (const BandDef& b : kBands)
                if (std::strcmp(b.name, def.band) == 0)
                    bd = &b;
            const QString bandName = QString::fromLatin1(bd->name);
            const double freq = bd->defaultFreqMhz;
            const QString mode = QString::fromLatin1(bd->defaultMode);
            auto* b = new QPushButton(QString::fromLatin1(def.label));
            b->setObjectName(QStringLiteral("bottomBand_") + bandName);
            b->setAccessibleName(bandName == QLatin1String("GEN") ? QStringLiteral("General coverage")
                                                                  : bandName);
            b->setToolTip(bandName == QLatin1String("GEN") ? QStringLiteral("GEN -- general coverage")
                                                           : QStringLiteral("%1 band").arg(bandName));
            b->setCheckable(true);
            b->setAutoDefault(false);
            b->setFocusPolicy(Qt::NoFocus);
            b->setFixedSize(24, 15);
            b->setProperty("hamBandLow", bd->lowMhz);
            b->setProperty("hamBandHigh", bd->highMhz);
            AetherSDR::ThemeManager::instance().applyStyleSheet(b, kHamBandsButtonStyle);
            connect(b, &QPushButton::clicked, this, [this, b, bandName, freq, mode] {
                // The lit frame follows the receiver (the poll below), not the click.
                {
                    const QSignalBlocker blocker(b);
                    b->setChecked(!b->isChecked());
                }
                if (!m_radioModel.isConnected())
                    return;
                auto* s = activeSlice();
                if (!s)
                    return;
                if (s->isLocked()) {
                    s->notifyTuneBlockedByLock();
                    return;
                }
                selectBand(s->panId(), bandName, freq, mode);
            });
            grid->addWidget(b, index / 6, index % 6);
            ++index;
            bandButtons.append(b);
        }
        bandsUnit->addWidget(bandsBox, 0, Qt::AlignVCenter);
        auto* bandsTimer = new QTimer(bandsBox);
        bandsTimer->setInterval(250);
        connect(bandsTimer, &QTimer::timeout, bandsBox, [this, bandsBox, bandButtons] {
            if (!bandsBox->isVisible())
                return;
            const SliceModel* s = m_radioModel.isConnected() ? activeSlice() : nullptr;
            const double mhz = s ? s->frequency() : -1.0;
            QPushButton* lit = nullptr;
            QPushButton* gen = bandButtons.isEmpty() ? nullptr : bandButtons.last();
            if (s) {
                for (QPushButton* b : bandButtons) {
                    if (b == gen)
                        continue;
                    if (mhz >= b->property("hamBandLow").toDouble()
                        && mhz <= b->property("hamBandHigh").toDouble())
                        lit = b;
                }
                if (!lit)
                    lit = gen;
            }
            for (QPushButton* b : bandButtons) {
                if (b->isChecked() != (b == lit)) {
                    const QSignalBlocker blocker(b);
                    b->setChecked(b == lit);
                }
            }
        });
        bandsTimer->start();
    }

    // ANAN fork build 951 (operator, 1.12: "a Show SWL Bands box in Bottom
    // Panel; ticked, the bottom bar gets the same set of buttons for the
    // broadcast bands. If there is an odd number of them, drop the lowest
    // one"): a left-group element "swl" (AppSettings "BottomPanelShowSwlBands",
    // off by default) -- the broadcast bands of the SWL button (kSwlBands,
    // as Thetis), drawn as the HAM bands, in two rows. 14 bands: none dropped.
    // A frame is lit while the active receiver is in that broadcast band and
    // in no amateur band; a click changes band as the band buttons do.
    {
        QHBoxLayout* swlUnit = makeBottomUnit(m_bottomLeftGroup, "swl");
        auto* swlBox = new QWidget;
        swlBox->setObjectName(QStringLiteral("bottomSwlBands"));
        auto* grid = new QGridLayout(swlBox);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(2);
        grid->setVerticalSpacing(2);
        // As the HAM bands' buttons (kHamBandsButtonStyle above).
        static const char* const kSwlBandsButtonStyle =
            "QPushButton { background: transparent; "
            "border: 1px solid {{color.background.2}}; "
            "border-radius: 2px; color: {{color.text.secondary}}; "
            "font-size: 9px; font-weight: normal; padding: 0px; }"
            "QPushButton:hover { color: {{color.text.primary}}; }"
            "QPushButton:checked { background: transparent; "
            "color: {{color.text.primary}}; "
            "border: 1px solid {{color.accent.dim}}; }"
            "QPushButton:pressed { border: 1px solid {{color.accent.dim}}; }";
        // An even number in two rows: with an odd count the lowest band
        // (the first) is left out.
        const int firstSwl = kSwlBandCount % 2;
        const int swlCols = (kSwlBandCount - firstSwl) / 2;
        QList<QPushButton*> swlButtons;
        int index = 0;
        for (int i = firstSwl; i < kSwlBandCount; ++i) {
            const BandDef& bd = kSwlBands[i];
            const QString bandName = QString::fromLatin1(bd.name);
            QString label = bandName;
            if (label.endsWith(QLatin1Char('m')))
                label.chop(1);
            const double freq = bd.defaultFreqMhz;
            const QString mode = QString::fromLatin1(bd.defaultMode);
            auto* b = new QPushButton(label);
            b->setObjectName(QStringLiteral("bottomSwlBand_") + bandName);
            b->setAccessibleName(QStringLiteral("Broadcast band ") + bandName);
            b->setToolTip(QStringLiteral("%1 broadcast band (%2 - %3 MHz)")
                              .arg(bandName)
                              .arg(bd.lowMhz, 0, 'f', 2)
                              .arg(bd.highMhz, 0, 'f', 2));
            b->setCheckable(true);
            b->setAutoDefault(false);
            b->setFocusPolicy(Qt::NoFocus);
            b->setFixedSize(24, 15);
            b->setProperty("swlBand", bandName);
            AetherSDR::ThemeManager::instance().applyStyleSheet(b, kSwlBandsButtonStyle);
            connect(b, &QPushButton::clicked, this, [this, b, bandName, freq, mode] {
                // The lit frame follows the receiver (the poll below), not the click.
                {
                    const QSignalBlocker blocker(b);
                    b->setChecked(!b->isChecked());
                }
                if (!m_radioModel.isConnected())
                    return;
                auto* s = activeSlice();
                if (!s)
                    return;
                if (s->isLocked()) {
                    s->notifyTuneBlockedByLock();
                    return;
                }
                selectBand(s->panId(), bandName, freq, mode);
            });
            grid->addWidget(b, index / swlCols, index % swlCols);
            ++index;
            swlButtons.append(b);
        }
        swlUnit->addWidget(swlBox, 0, Qt::AlignVCenter);
        auto* swlTimer = new QTimer(swlBox);
        swlTimer->setInterval(250);
        connect(swlTimer, &QTimer::timeout, swlBox, [this, swlBox, swlButtons] {
            if (!swlBox->isVisible())
                return;
            const SliceModel* s = m_radioModel.isConnected() ? activeSlice() : nullptr;
            QString band;
            if (s && BandSettings::bandForFrequency(s->frequency()) == QLatin1String("GEN"))
                band = BandSettings::swlBandForFrequency(s->frequency());
            for (QPushButton* b : swlButtons) {
                const bool on = !band.isEmpty() && b->property("swlBand").toString() == band;
                if (b->isChecked() != on) {
                    const QSignalBlocker blocker(b);
                    b->setChecked(on);
                }
            }
        });
        swlTimer->start();
    }

    // ANAN fork build 978 (operator, 04.12): View > Appearance > Bottom Panel
    // > "Show AetherDSP Presets" (off by default, AppSettings
    // "BottomPanelShowAeDspPresets"): AeR1..AeR4 over AeT1..AeT4, drawn as the
    // band buttons; a click applies / releases a preset, a right-click offers
    // Save (aeDspPresetClicked / aeDspPresetSave).
    {
        QHBoxLayout* aeUnit = makeBottomUnit(m_bottomLeftGroup, "aedsp");
        auto* aeBox = new QWidget;
        aeBox->setObjectName(QStringLiteral("bottomAeDspPresets"));
        auto* grid = new QGridLayout(aeBox);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(2);
        grid->setVerticalSpacing(2);
        // As the band buttons; an empty slot's text is dimmer.
        static const char* const kAeDspButtonStyle =
            "QPushButton { background: transparent; "
            "border: 1px solid {{color.background.2}}; "
            "border-radius: 2px; color: {{color.text.secondary}}; "
            "font-size: 9px; font-weight: normal; padding: 0px; }"
            "QPushButton[aeDspEmpty=\"true\"] { color: {{color.text.disabled}}; }"
            "QPushButton:hover { color: {{color.text.primary}}; }"
            "QPushButton:checked { background: transparent; "
            "color: {{color.text.primary}}; "
            "border: 1px solid {{color.accent.dim}}; }"
            "QPushButton:pressed { border: 1px solid {{color.accent.dim}}; }";
        m_aeDspPresetButtons.clear();
        for (int row = 0; row < 2; ++row) {
            const bool tx = row == 1;
            for (int slot = 1; slot <= 4; ++slot) {
                const QString name = QStringLiteral("Ae%1%2")
                                         .arg(tx ? QLatin1Char('T') : QLatin1Char('R'))
                                         .arg(slot);
                auto* b = new QPushButton(name);
                b->setObjectName(QStringLiteral("bottomAeDspPreset_") + name);
                b->setAccessibleName(QStringLiteral("AetherDSP preset ") + name);
                b->setCheckable(true);
                b->setAutoDefault(false);
                b->setFocusPolicy(Qt::NoFocus);
                b->setFixedSize(30, 15);
                b->setContextMenuPolicy(Qt::CustomContextMenu);
                AetherSDR::ThemeManager::instance().applyStyleSheet(b, kAeDspButtonStyle);
                connect(b, &QPushButton::clicked, this, [this, tx, slot] {
                    aeDspPresetClicked(tx, slot);   // it sets the lit state itself
                });
                connect(b, &QWidget::customContextMenuRequested, this,
                        [this, b, tx, slot](const QPoint& pos) {
                    QMenu menu(b);
                    QAction* save = menu.addAction(tr("Save"));
                    save->setToolTip(tr("Store the current settings in this preset"));
                    if (menu.exec(b->mapToGlobal(pos)) == save)
                        aeDspPresetSave(tx, slot);
                });
                grid->addWidget(b, row, slot - 1);
                m_aeDspPresetButtons.append(QPointer<QPushButton>(b));
            }
        }
        aeUnit->addWidget(aeBox, 0, Qt::AlignVCenter);
        aeDspPresetSyncButtons();
    }

    // ANAN fork build 843 (operator, 27.11): View > Appearance > Bottom Panel
    // > "Show Modes" (off by default, AppSettings "BottomPanelShowModes"): a
    // left-group element of 8 small buttons in two rows of four, drawn as the
    // band buttons -- a mirror of the active receiver's flag mode buttons.
    // Every 250 ms (so at the start and when it is switched on too) each one
    // copies its flag button's mode, lit state and availability; a click is
    // a click on that flag button, so the rules are the same (a second click
    // on a sideband mode swaps it, FDV / FTX as there) and both stay in step.
    {
        QHBoxLayout* modesUnit = makeBottomUnit(m_bottomLeftGroup, "modes");
        auto* modesBox = new QWidget;
        modesBox->setObjectName(QStringLiteral("bottomModes"));
        auto* grid = new QGridLayout(modesBox);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(2);
        grid->setVerticalSpacing(2);
        static const char* const kModesButtonStyle =
            "QPushButton { background: transparent; "
            "border: 1px solid {{color.background.2}}; "
            "border-radius: 2px; color: {{color.text.secondary}}; "
            "font-size: 9px; font-weight: normal; padding: 0px; }"
            "QPushButton:hover { color: {{color.text.primary}}; }"
            "QPushButton:checked { background: transparent; "
            "color: {{color.text.primary}}; "
            "border: 1px solid {{color.accent.dim}}; }"
            "QPushButton:pressed { border: 1px solid {{color.accent.dim}}; }"
            "QPushButton:disabled { color: {{color.text.disabled}}; }";
        // The flag button `slot` of the active receiver, if any.
        auto flagButton = [this](int slot) -> QPushButton* {
            SliceModel* s = m_radioModel.isConnected() ? activeSlice() : nullptr;
            SpectrumWidget* sw = s ? spectrumForSlice(s) : nullptr;
            VfoWidget* v = sw ? sw->vfoWidget(s->sliceId()) : nullptr;
            return v ? v->findChild<QPushButton*>(QStringLiteral("vfoQuickMode%1").arg(slot)) : nullptr;
        };
        QList<QPushButton*> modeButtons;
        for (int i = 0; i < 8; ++i) {
            auto* b = new QPushButton(QStringLiteral("-"));
            b->setObjectName(QStringLiteral("bottomMode%1").arg(i));
            b->setCheckable(true);
            b->setAutoDefault(false);
            b->setFocusPolicy(Qt::NoFocus);
            b->setFixedSize(30, 15);
            AetherSDR::ThemeManager::instance().applyStyleSheet(b, kModesButtonStyle);
            grid->addWidget(b, i / 4, i % 4);
            modeButtons.append(b);
        }
        auto syncModes = [modesBox, modeButtons, flagButton] {
            if (!modesBox->isVisible())
                return;
            for (int i = 0; i < modeButtons.size(); ++i) {
                QPushButton* b = modeButtons[i];
                QPushButton* f = flagButton(i);
                const QString text = f ? f->text() : QStringLiteral("-");
                if (b->text() != text)
                    b->setText(text);
                const bool on = f && f->isChecked();
                if (b->isChecked() != on) {
                    const QSignalBlocker blocker(b);
                    b->setChecked(on);
                }
                const bool enabled = f && f->isEnabled();
                if (b->isEnabled() != enabled)
                    b->setEnabled(enabled);
                const QString tip = f ? f->toolTip() : QString();
                if (b->toolTip() != tip)
                    b->setToolTip(tip);
            }
        };
        for (int i = 0; i < modeButtons.size(); ++i) {
            QPushButton* b = modeButtons[i];
            connect(b, &QPushButton::clicked, this, [b, i, flagButton, syncModes] {
                {
                    // The lit state follows the flag button, not the click.
                    const QSignalBlocker blocker(b);
                    b->setChecked(!b->isChecked());
                }
                if (QPushButton* f = flagButton(i))
                    f->click();   // the flag button's own handler: the same rules
                syncModes();
            });
        }
        modesUnit->addWidget(modesBox, 0, Qt::AlignVCenter);
        auto* modesTimer = new QTimer(modesBox);
        modesTimer->setInterval(250);
        connect(modesTimer, &QTimer::timeout, modesBox, syncModes);
        modesTimer->start();
    }

    m_stationNickLabel = new QLabel("N0CALL");
    AetherSDR::ThemeManager::instance().applyStyleSheet(
        m_stationNickLabel, statusBarStationLabelStyle(kStationFontPx));
    m_stationNickLabel->setProperty(kStationFontPxProperty, kStationFontPx);
    m_stationNickLabel->setAlignment(Qt::AlignCenter);
    // Build 256: a fixed-height box, centred in the bar (it used to stretch
    // to the bar's height); the width follows the text.
    m_stationNickLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_stationNickLabel->setFixedHeight(kStationBoxHeightPx);
    setStatusBarStationText(m_stationNickLabel, m_stationNickLabel->text());
    // Build 253 (operator, 10.11): an ordinary arrow. Build 512 (19.11): a
    // click opens the device settings (MainWindow::eventFilter).
    m_stationNickLabel->setCursor(Qt::ArrowCursor);
    m_stationNickLabel->setToolTip(tr("Station name -- the radio's nickname\n"
                                      "(set in Radio Setup > Radio > Nickname).\n"
                                      "Click to open the device settings."));
    m_stationNickLabel->installEventFilter(this);
    // Build 832: not in the bar's layout -- centred on the whole bar by
    // layoutBottomCenter().
    m_stationNickLabel->setParent(m_statusBarContainer);
    m_stationLabel = m_stationNickLabel;  // alias for existing references
    // ANAN fork build 518 (operator, 19.11: "until the radio is on the frame
    // does not follow the text and the text does not fit"). OUR ERROR: the
    // frame was sized once, above, BEFORE the label was put into the bar --
    // in the bar it takes the bar's font, which is wider, and nothing sized
    // it again until a radio connected. It is sized again now that it is in
    // place, and whenever its font or style changes (MainWindow::eventFilter).
    refitStationLabel();
    // ANAN fork build 821 (operator, 27.11): View > Appearance > Bottom
    // Panel > "Show Station Name" (on by default, AppSettings
    // "BottomPanelShowStationName") hides / shows the station name in the
    // middle of the bar.
    m_stationNickLabel->setVisible(AppSettings::instance()
        .value(QStringLiteral("BottomPanelShowStationName"), QStringLiteral("True"))
        .toString() == QLatin1String("True"));

    hbox->addStretch(1);

    // ── Right section ────────────────────────────────────────────────────
    // Reserve consistent width for the compact telemetry stacks so updates
    // do not cause the status bar to reshuffle as values change.
    constexpr int kTelemetryStackMinWidth = 84;
    auto reserveTelemetryStack = [](QWidget* stack, const QStringList& samples) {
        reserveStatusBarStackWidth(stack, samples, kTelemetryStackMinWidth);
    };

    // ANAN fork build 830 (operator, 27.11: "the first element on the right
    // still has no separator"): the right section's leading separator, for
    // when its first visible element is GPS or PA (neither starts with one of
    // its own); applyBottomPanelLayout shows it.
    {
        QLabel* rightStartSep = addSep();
        rightStartSep->setObjectName(QStringLiteral("bottomRightStartSep"));
        rightStartSep->hide();
    }

    // GPS satellites (top) + lock status (bottom) stacked
    auto* gpsStack = new QPushButton;
    gpsStack->setObjectName(QStringLiteral("gpsStatusButton"));
    gpsStack->setAutoDefault(false);
    gpsStack->setDefault(false);
    gpsStack->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    gpsStack->setCursor(Qt::PointingHandCursor);
    gpsStack->setFocusPolicy(Qt::TabFocus);
    gpsStack->setToolTip(QStringLiteral("Open AetherGPS"));
    gpsStack->setAccessibleName(QStringLiteral("GPS and station location"));
    gpsStack->setAccessibleDescription(
        QStringLiteral("Open the live GPS, map, satellite reception, and time dashboard"));
    // Flat, label-style rest state so the rows share baselines with the
    // neighbouring telemetry stacks; hover/pressed/focus keep it
    // discoverable. Qt honours QSS `outline` only on :focus, so hover uses
    // `border`. Neither shifts the child layout; `padding` would, so do not
    // add it.
    ThemeManager::instance().applyStyleSheet(gpsStack, QStringLiteral(
        "QPushButton { background: transparent; border: none; padding: 0; }"
        "QPushButton:hover { background: {{color.background.1}}; "
        "border: 1px solid {{color.border.strong}}; }"
        "QPushButton:pressed { background: {{color.background.2}}; }"
        "QPushButton:focus { outline: 1px solid {{color.border.accent}}; }"));
    connect(gpsStack, &QPushButton::clicked,
            this, &MainWindow::showGpsLocationDialog);
    reserveTelemetryStack(gpsStack, {
        QStringLiteral("GPS: 12/12"),
        QStringLiteral("Ref: Ext 10M"),
        QStringLiteral("[Unlocked]"),
        QStringLiteral("[No 10M]")
    });
    auto* gpsVbox = new QVBoxLayout(gpsStack);
    gpsVbox->setContentsMargins(0, 0, 0, 0);
    gpsVbox->setSpacing(0);
    gpsVbox->setAlignment(Qt::AlignVCenter);
    m_gpsLabel = new QLabel("");
    m_gpsLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
    applyStatusBarCompactLabelStyle(m_gpsLabel, QStringLiteral("{{color.text.secondary}}"));
    m_gpsLabel->setAlignment(Qt::AlignCenter);
    m_gpsStatusLabel = new QLabel("");
    m_gpsStatusLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
    applyStatusBarCompactLabelStyle(m_gpsStatusLabel, QStringLiteral("{{color.text.secondary}}"));
    m_gpsStatusLabel->setAlignment(Qt::AlignCenter);
    gpsVbox->addWidget(m_gpsLabel);
    gpsVbox->addWidget(m_gpsStatusLabel);
    hbox->addWidget(gpsStack);
    m_gpsStatusButton = gpsStack;

    m_gpsSeparator = addSep();

    // CPU (top) + Memory (bottom) stacked
    {
        auto* cpuStack = new QWidget;
        // Build 826 (operator, 27.11: on the right "the distance to the start
        // of the elements is too large" -- the text sat centred in a reserved
        // 84 px + 16 px box): the lines left-aligned, next to the separator
        // as on the left, the box only as wide as the widest usual text.
        cpuStack->setMinimumWidth(statusBarCompactTextWidth({
            QStringLiteral("CPU: 99.9%"),
            QStringLiteral("Mem: 9999 MB")
        }, 2));
        auto* cpuVbox = new QVBoxLayout(cpuStack);
        cpuVbox->setContentsMargins(0, 0, 0, 0);
        cpuVbox->setSpacing(0);
        cpuVbox->setAlignment(Qt::AlignVCenter);
        m_cpuLabel = new QLabel("CPU: \u2014");
        applyStatusBarCompactLabelStyle(m_cpuLabel, QStringLiteral("{{color.text.secondary}}"));
        m_cpuLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);   // build 826
        m_cpuLabel->setToolTip("AetherSDR process CPU usage");
        m_memLabel = new QLabel("Mem: \u2014");
        applyStatusBarCompactLabelStyle(m_memLabel, QStringLiteral("{{color.text.label}}"));
        m_memLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);   // build 826
#if defined(Q_OS_WIN)
        m_memLabel->setToolTip("AetherSDR process working set (matches Task Manager)");
#elif defined(Q_OS_MACOS)
        m_memLabel->setToolTip("AetherSDR process physical footprint (matches Activity Monitor)");
#else
        m_memLabel->setToolTip("AetherSDR process resident set (VmRSS from /proc/self/status)");
#endif
        cpuVbox->addWidget(m_cpuLabel);
        cpuVbox->addWidget(m_memLabel);
        // ANAN fork build 822 (operator, 27.11): View > Appearance > Bottom
        // Panel > "Show CPU Usage" (on by default, AppSettings
        // "BottomPanelShowCpu"). Build 823: a unit of the right group (the
        // group stands at the right end, after PA / TGXL / PGXL).
        cpuStack->setObjectName(QStringLiteral("bottomCpuStatus"));
        makeBottomUnit(m_bottomRightGroup, "cpu")->addWidget(cpuStack);

        m_cpuTimer = new QTimer(this);
        m_cpuTimer->setInterval(1500);
        connect(m_cpuTimer, &QTimer::timeout, this, [this]() {
            double cpuPct = -1.0;
#ifdef Q_OS_WIN
            static FILETIME prevKernel{}, prevUser{};
            static qint64 prevWall = 0;
            FILETIME creation, exit, kernel, user;
            if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
                auto toUs = [](const FILETIME& ft) -> qint64 {
                    return (static_cast<qint64>(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) / 10;
                };
                qint64 now = QDateTime::currentMSecsSinceEpoch() * 1000;
                qint64 cpuUs = toUs(kernel) + toUs(user);
                qint64 prevCpuUs = toUs(prevKernel) + toUs(prevUser);
                if (prevWall > 0) {
                    qint64 wallDelta = now - prevWall;
                    qint64 cpuDelta = cpuUs - prevCpuUs;
                    if (wallDelta > 0)
                        cpuPct = 100.0 * cpuDelta / wallDelta / QThread::idealThreadCount();
                }
                prevKernel = kernel;
                prevUser = user;
                prevWall = now;
            }
#else
            // POSIX (Linux + macOS): getrusage
            static qint64 prevUserUs = 0, prevSysUs = 0, prevWallMs = 0;
            struct rusage ru;
            if (getrusage(RUSAGE_SELF, &ru) == 0) {
                qint64 userUs = ru.ru_utime.tv_sec * 1000000LL + ru.ru_utime.tv_usec;
                qint64 sysUs  = ru.ru_stime.tv_sec * 1000000LL + ru.ru_stime.tv_usec;
                qint64 nowMs  = QDateTime::currentMSecsSinceEpoch();
                if (prevWallMs > 0) {
                    qint64 wallDelta = (nowMs - prevWallMs) * 1000; // to microseconds
                    qint64 cpuDelta  = (userUs - prevUserUs) + (sysUs - prevSysUs);
                    if (wallDelta > 0)
                        cpuPct = 100.0 * cpuDelta / wallDelta / QThread::idealThreadCount();
                }
                prevUserUs = userUs;
                prevSysUs  = sysUs;
                prevWallMs = nowMs;
            }
#endif
            if (cpuPct >= 0.0) {
                QString color = "#8aa8c0";
                if (cpuPct >= 80.0) color = "#e05050";
                else if (cpuPct >= 50.0) color = "#f0c040";
                m_cpuLabel->setText(QString("CPU: %1%").arg(cpuPct, 0, 'f', 1));
                applyStatusBarCompactLabelStyle(m_cpuLabel, color);
            }

            // Memory: report the "what the OS sees right now" footprint, not the
            // per-process high-water mark. ru_maxrss is monotonic and excludes
            // compressed/IOKit/purgeable memory on macOS, so it disagrees badly
            // with Activity Monitor — see issue #3197.
            quint64 memBytes = 0;
#ifdef Q_OS_WIN
            PROCESS_MEMORY_COUNTERS pmc;
            if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
                memBytes = pmc.WorkingSetSize;
            }
#elif defined(Q_OS_MACOS)
            task_vm_info_data_t info{};
            mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
            if (task_info(mach_task_self(), TASK_VM_INFO,
                          reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS) {
                memBytes = info.phys_footprint;
            }
#else
            // /proc files report size 0 via stat(), so QFile::atEnd() returns true
            // immediately (pos >= size → 0 >= 0). Drive the loop off readLine()
            // returning empty instead.
            QFile statusFile("/proc/self/status");
            if (statusFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
                QByteArray line;
                while (!(line = statusFile.readLine()).isEmpty()) {
                    if (line.startsWith("VmRSS:")) {
                        memBytes = line.mid(6).trimmed().split(' ').first().toULongLong() * 1024ULL;
                        break;
                    }
                }
            }
#endif
            if (memBytes > 0) {
                double mb = memBytes / (1024.0 * 1024.0);
                m_memLabel->setText(QString("Mem: %1 MB").arg(static_cast<int>(mb)));
            }
        });
        m_cpuTimer->start();
    }

    // Build 250: this separator went before the Network block, now hidden.
    QLabel* const netSep = addSep();

    // PA temp (top) + supply voltage (bottom) stacked
    auto* paStack = new QWidget;
    m_paStack = paStack;
    reserveTelemetryStack(paStack, {
        QStringLiteral("PA 248.0°F"),
        QStringLiteral("PA 120.0°C"),
        QStringLiteral("99.99 V")
    });
    auto* paVbox = new QVBoxLayout(paStack);
    paVbox->setContentsMargins(0, 0, 0, 0);
    paVbox->setSpacing(0);
    paVbox->setAlignment(Qt::AlignVCenter);
    m_paTempLabel = new QLabel("");
    applyStatusBarCompactLabelStyle(m_paTempLabel, QStringLiteral("{{color.text.secondary}}"));
    m_paTempLabel->setAlignment(Qt::AlignCenter);
    m_paTempLabel->setCursor(Qt::PointingHandCursor);
    m_paTempLabel->installEventFilter(this);
    updatePaTempLabel();
    m_supplyVoltLabel = new QLabel("");
    applyStatusBarCompactLabelStyle(m_supplyVoltLabel, QStringLiteral("{{color.text.label}}"));
    m_supplyVoltLabel->setAlignment(Qt::AlignCenter);
    paVbox->addWidget(m_paTempLabel);
    paVbox->addWidget(m_supplyVoltLabel);
    // ANAN-100D port (operator, 31.10): no PA temperature / supply voltage
    // in the status bar -- kept, hidden, for the code that updates them.
    auto* ananHiddenPa = new QWidget(m_statusBarContainer);
    ananHiddenPa->hide();
    auto* ananHiddenPaBox = new QHBoxLayout(ananHiddenPa);
    ananHiddenPaBox->addWidget(paStack);
    m_paSeparator = new QLabel(QStringLiteral(" · "));
    ananHiddenPaBox->addWidget(m_paSeparator);

    // Network label (top) + quality (bottom) stacked
    auto* netStack = new QWidget;
    m_networkStatusBlock = netStack;
    netStack->setObjectName(QStringLiteral("networkStatusBlock"));
    netStack->setAccessibleName(tr("Network diagnostics"));
    netStack->setAccessibleDescription(
        tr("Double-click or press Return/Enter to open Network Diagnostics"));
    keyboardOperable(netStack);
    netStack->installEventFilter(this);
    reserveTelemetryStack(netStack, {
        QStringLiteral("Network:"),
        QStringLiteral("[Very Good]")
    });
    netStack->setCursor(Qt::PointingHandCursor);
    auto* netVbox = new QVBoxLayout(netStack);
    netVbox->setContentsMargins(0, 0, 0, 0);
    netVbox->setSpacing(0);
    netVbox->setAlignment(Qt::AlignVCenter);
    auto* netTitle = new QLabel("Network:");
    applyStatusBarCompactLabelStyle(netTitle, QStringLiteral("{{color.text.secondary}}"));
    netTitle->setAlignment(Qt::AlignCenter);
    // Both rows share the container's hover and double-click hit area.
    netTitle->setAttribute(Qt::WA_TransparentForMouseEvents);
    netVbox->addWidget(netTitle);
    m_networkLabel = new QLabel("");
    m_networkLabel->setAccessibleName(tr("Network status"));
    m_networkLabel->setAccessibleDescription(tr("Network quality"));
    applyStatusBarCompactLabelStyle(m_networkLabel, QStringLiteral("{{color.text.label}}"));
    m_networkLabel->setTextFormat(Qt::RichText);
    m_networkLabel->setAlignment(Qt::AlignCenter);
    m_networkLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
    // Direct bridge events can still address the readout by accessible name.
    m_networkLabel->installEventFilter(this);
    m_networkLabel->setToolTip(buildNetworkTooltip(m_radioModel,
                                                   m_adaptiveFpsCap,
                                                   m_radioModel.pendingThrottleLift()));
    netStack->setToolTip(m_networkLabel->toolTip());
    m_networkTooltipRefreshTimer.setInterval(1000);
    connect(&m_networkTooltipRefreshTimer, &QTimer::timeout, this, [this] {
        if (!m_networkStatusBlock
            || (!m_networkStatusBlock->underMouse() && !m_networkLabel->underMouse())) {
            m_networkTooltipRefreshTimer.stop();
            return;
        }
        const QString tooltip = buildNetworkTooltip(m_radioModel,
                                                     m_adaptiveFpsCap,
                                                     m_radioModel.pendingThrottleLift());
        m_networkLabel->setToolTip(tooltip);
        m_networkStatusBlock->setToolTip(tooltip);
        const QPoint pos = m_networkStatusBlock->mapToGlobal(
            QPoint(m_networkStatusBlock->width() / 2, 0));
        QToolTip::showText(pos, tooltip, m_networkStatusBlock);
    });
    netVbox->addWidget(m_networkLabel);
    hbox->addWidget(netStack);
    // Build 250 (operator, 10.11): no "Network: quality" in the status bar.
    // Kept, hidden, for the code that updates it; Network Diagnostics stays
    // in the menus.
    netSep->hide();
    netStack->hide();

    m_tgxlSeparator = addSep();
    m_tgxlSeparator->setVisible(false);

    // TUN container — two-label stack matching the CPU/PA/Network pattern.
    // Minimum width is sized to the longest possible state string ("STANDBY")
    // so the top label never shifts when the bottom label cycles through states.
    m_tgxlContainer = new QWidget;
    m_tgxlContainer->setCursor(Qt::PointingHandCursor);
    m_tgxlContainer->setToolTip("Tuner Genius XL\nClick to cycle OPERATE / BYPASS / STANDBY");
    m_tgxlContainer->setAccessibleName("Tuner Genius XL status");
    m_tgxlContainer->setAccessibleDescription("Click to cycle between OPERATE, BYPASS, and STANDBY");
    m_tgxlContainer->setProperty("aetherStateCycle",
        QStringLiteral("Press to cycle between OPERATE, BYPASS, and STANDBY"));
    m_tgxlContainer->installEventFilter(this);
    keyboardOperable(m_tgxlContainer);
    m_tgxlContainer->setVisible(false);
    {
        auto* vbox = new QVBoxLayout(m_tgxlContainer);
        vbox->setContentsMargins(0, 0, 0, 4);
        vbox->setSpacing(0);
        vbox->setAlignment(Qt::AlignVCenter);
        m_tgxlIndicator = new QLabel("TUN");
        m_tgxlIndicator->setStyleSheet("QLabel { font-size:18px; font-weight:bold; }");
        m_tgxlIndicator->setAlignment(Qt::AlignCenter);
        m_tgxlStateLabel = new QLabel("STANDBY");
        m_tgxlStateLabel->setStyleSheet("QLabel { font-size:11px; }");
        m_tgxlStateLabel->setAlignment(Qt::AlignCenter);
        // Fix minimum width to the widest state so "TUN" never shifts.
        // Use an explicit QFont at the correct pixel size — the stylesheet hasn't
        // been processed yet so label->font() would return the wrong metrics.
        {
            QFont f = m_tgxlStateLabel->font();
            f.setPixelSize(11);
            const int minW = QFontMetrics(f).horizontalAdvance("STANDBY") + 16;
            m_tgxlStateLabel->setMinimumWidth(minW);
            m_tgxlContainer->setMinimumWidth(minW);
        }
        vbox->addWidget(m_tgxlIndicator);
        vbox->addWidget(m_tgxlStateLabel);
    }
    hbox->addWidget(m_tgxlContainer);

    m_pgxlSeparator = addSep();
    m_pgxlSeparator->setVisible(false);

    // AMP container — same pattern; PGXL has no BYPASS so widest state is "STANDBY".
    m_pgxlContainer = new QWidget;
    m_pgxlContainer->setCursor(Qt::PointingHandCursor);
    m_pgxlContainer->setToolTip("Power Genius XL\nClick to cycle OPERATE / STANDBY");
    m_pgxlContainer->setAccessibleName("Power Genius XL status");
    m_pgxlContainer->setAccessibleDescription("Click to cycle between OPERATE and STANDBY");
    m_pgxlContainer->setProperty("aetherStateCycle",
        QStringLiteral("Press to cycle between OPERATE and STANDBY"));
    m_pgxlContainer->installEventFilter(this);
    keyboardOperable(m_pgxlContainer);
    m_pgxlContainer->setVisible(false);
    {
        auto* vbox = new QVBoxLayout(m_pgxlContainer);
        vbox->setContentsMargins(0, 0, 0, 4);
        vbox->setSpacing(0);
        vbox->setAlignment(Qt::AlignVCenter);
        m_pgxlIndicator = new QLabel("AMP");
        m_pgxlIndicator->setStyleSheet("QLabel { font-size:18px; font-weight:bold; }");
        m_pgxlIndicator->setAlignment(Qt::AlignCenter);
        m_pgxlStateLabel = new QLabel("STANDBY");
        m_pgxlStateLabel->setStyleSheet("QLabel { font-size:11px; }");
        m_pgxlStateLabel->setAlignment(Qt::AlignCenter);
        {
            QFont f = m_pgxlStateLabel->font();
            f.setPixelSize(11);
            const int minW = QFontMetrics(f).horizontalAdvance("STANDBY") + 16;
            m_pgxlStateLabel->setMinimumWidth(minW);
            m_pgxlContainer->setMinimumWidth(minW);
        }
        vbox->addWidget(m_pgxlIndicator);
        vbox->addWidget(m_pgxlStateLabel);
    }
    hbox->addWidget(m_pgxlContainer);

    // Build 564: the "UTC Time:" clock of build 255, at the right end -- the
    // place of the date / time stack, which is no longer shown.
    hbox->addWidget(m_bottomRightGroup);   // build 823
    {
        QHBoxLayout* utcUnit = makeBottomUnit(m_bottomRightGroup, "utc");   // build 823
        auto* utcStack = new QWidget;
        utcStack->setObjectName(QStringLiteral("ananUtcClock"));
        utcStack->setAccessibleName(QStringLiteral("UTC time"));
        // Build 569 (operator, 21.11: "pressed to the right edge, the text is
        // cut"): the width of the date / time stack whose place this is --
        // reserved the same way, both rows at the telemetry minimum.
        // Build 826: left-aligned, as wide as its text (as CPU above).
        // Build 1005: the top line is the UTC date (see tick below).
        // ANAN fork build 1008 (operator, 06.12: "as the seconds change the
        // element tries to rescale and the whole group jerks"): a fixed
        // width, that of the widest digit in every place -- the digits of a
        // proportional font differ in width, and a minimum let the stack
        // grow and shrink with each second.
        {
            QStringList samples;
            for (char d = '0'; d <= '9'; ++d) {
                const QString dd = QString(2, QLatin1Char(d));
                samples << dd + QLatin1Char(':') + dd + QLatin1Char(':') + dd
                        << dd + QLatin1Char('/') + dd + QLatin1Char('/') + dd
                        << dd + QLatin1Char('-') + dd + QLatin1Char('-') + dd;
            }
            utcStack->setFixedWidth(statusBarCompactTextWidth(samples, 4));
        }
        auto* utcBox = new QVBoxLayout(utcStack);
        utcBox->setContentsMargins(0, 0, 0, 0);
        utcBox->setSpacing(0);
        utcBox->setAlignment(Qt::AlignVCenter);
        auto* utcTitle = new QLabel(QStringLiteral("UTC Time:"));
        applyStatusBarCompactLabelStyle(utcTitle, QStringLiteral("{{color.text.secondary}}"));
        utcTitle->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);   // build 826
        auto* utcValue = new QLabel(QStringLiteral("00:00:00"));
        // Build 328 (operator, 12.11: the time line stood out on its own): the
        // same colour as its "UTC Time:" title and the bar's other labels.
        applyStatusBarCompactLabelStyle(utcValue, QStringLiteral("{{color.text.secondary}}"));
        utcValue->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);   // build 826
        utcBox->addWidget(utcTitle);
        utcBox->addWidget(utcValue);
        utcUnit->addWidget(utcStack);
        auto* utcTimer = new QTimer(utcStack);
        // ANAN fork build 1005 (operator, 06.12: "instead of the top caption
        // write the date -- year, month and day; the American way if the band
        // plan chosen is the USA one"): the UTC date over the UTC time,
        // MM/dd/yyyy with the ARRL (US) band plan (View > Band Plan),
        // yyyy-MM-dd with any other.
        auto tick = [this, utcTitle, utcValue, utcStack, utcTimer] {
            const QDateTime now = QDateTime::currentDateTimeUtc();
            const bool us = m_bandPlanMgr
                && m_bandPlanMgr->activePlanName().contains(QLatin1String("(US)"));
            // Build 1007 (operator, 06.12: "the year short"): two digits.
            utcTitle->setText(now.toString(us ? QStringLiteral("MM/dd/yy")
                                              : QStringLiteral("yy-MM-dd")));
            utcValue->setText(now.toString(QStringLiteral("HH:mm:ss")));
            // ANAN fork build 1016 (operator, 08.12: "the date is cut on the
            // right -- with dashes it is longer than the time line. Work out
            // which line is longer and give it the placement against the
            // panel's edge the bottom line has now; the shorter one centred on
            // the longer"). The width came from a 12 px default font (build
            // 1008), not the labels' own, so a dashed date could outgrow it.
            // Now each line's widest form (the widest digit in every place,
            // its own separators) is measured with its label's own font; the
            // stack is as wide as the longer one; the longer line is
            // left-aligned (the bottom line's placement, build 826), the
            // shorter centred over / under it. Widest forms, so the width
            // does not move with the seconds (build 1008).
            auto widest = [](const QFontMetrics& fm, QChar sep) {
                int best = 0;
                for (char d = '0'; d <= '9'; ++d) {
                    const QString dd = QString(2, QLatin1Char(d));
                    best = std::max(best, fm.horizontalAdvance(dd + sep + dd + sep + dd));
                }
                return best;
            };
            utcTitle->ensurePolished();
            utcValue->ensurePolished();
            const int dateW = widest(utcTitle->fontMetrics(), us ? QLatin1Char('/') : QLatin1Char('-'));
            const int timeW = widest(utcValue->fontMetrics(), QLatin1Char(':'));
            // Build 1022 (operator, 08.12, screenshot: "12/09/26" over
            // "03:47:19" -- the time's figures 2 px left of the date's):
            // build 1021 centred the advance widths, but the visible figures
            // do not fill them -- the "1" of the date stands well inside its
            // cell, the slashes are wide. Now the INK is centred: the date's
            // own text (it changes once a day) against "00:00:00" for the
            // time (its first and last figures sit in their cells as the "0"
            // does, so the seconds do not move it). The line whose ink centre
            // lies further right keeps no indent; the other is indented by the
            // difference.
            const QRectF dateInk = QFontMetricsF(utcTitle->font()).tightBoundingRect(utcTitle->text());
            const QRectF timeInk = QFontMetricsF(utcValue->font())
                                       .tightBoundingRect(QStringLiteral("00:00:00"));
            const double inkShift = dateInk.center().x() - timeInk.center().x();
            const int timeIndent = inkShift > 0.0 ? static_cast<int>(std::lround(inkShift)) : 0;
            const int dateIndent = inkShift < 0.0 ? static_cast<int>(std::lround(-inkShift)) : 0;
            const int stackW = std::max(dateIndent + dateW, timeIndent + timeW) + 4;
            if (utcStack->width() != stackW || utcStack->minimumWidth() != stackW)
                utcStack->setFixedWidth(stackW);
            const Qt::Alignment leftAlign = Qt::AlignLeft | Qt::AlignVCenter;
            if (utcTitle->alignment() != leftAlign)
                utcTitle->setAlignment(leftAlign);
            if (utcValue->alignment() != leftAlign)
                utcValue->setAlignment(leftAlign);
            if (utcTitle->indent() != dateIndent)
                utcTitle->setIndent(dateIndent);
            if (utcValue->indent() != timeIndent)
                utcValue->setIndent(timeIndent);
            utcStack->setToolTip(now.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss 'UTC'")));
            // Next tick just after the next whole second.
            utcTimer->start(1000 - now.time().msec() + 5);
        };
        utcTimer->setSingleShot(true);
        connect(utcTimer, &QTimer::timeout, utcStack, tick);
        tick();
        // Build 822: View > Appearance > Bottom Panel > "Show UTC Time" (on by
        // default, AppSettings "BottomPanelShowUtc"). Build 823: a unit of the
        // right group.
    }

    // The date / time stack that stood here. Kept, hidden: its labels are
    // still written by the GPS / system clock code.
    // UTC date (top) + UTC time (bottom) stacked, right-aligned. Two-row
    // layout matches all other telemetry stacks in the status bar (#1583).
    auto* timeStack = new QWidget;
    reserveTelemetryStack(timeStack, {
        QStringLiteral("12/31/2026"),
        QStringLiteral("31/12/2026"),
        QStringLiteral("HH:mm:ssZ")
    });
    auto* timeVbox = new QVBoxLayout(timeStack);
    timeVbox->setContentsMargins(0, 0, 0, 0);
    timeVbox->setSpacing(0);
    timeVbox->setAlignment(Qt::AlignVCenter);
    m_gpsDateLabel = new QLabel("");
    applyStatusBarCompactLabelStyle(m_gpsDateLabel, QStringLiteral("{{color.text.secondary}}"));
    m_gpsDateLabel->setAlignment(Qt::AlignCenter);
    m_gpsDateLabel->setMinimumWidth(kTelemetryStackMinWidth);
    m_gpsTimeLabel = new QLabel("");
    m_gpsTimeLabel->setAccessibleName(tr("UTC time"));
    applyStatusBarCompactLabelStyle(m_gpsTimeLabel, QStringLiteral("{{color.text.secondary}}"));
    m_gpsTimeLabel->setAlignment(Qt::AlignCenter);
    m_gpsTimeLabel->setMinimumWidth(kTelemetryStackMinWidth);
    timeVbox->addWidget(m_gpsDateLabel);
    timeVbox->addWidget(m_gpsTimeLabel);
    hbox->addWidget(timeStack);
    timeStack->hide();

    statusBar()->addWidget(m_statusBarContainer, 1);
    wireStatusBarMessages();
    // Build 823: the Bottom Panel's order and visibility; re-checked every
    // 250 ms for the right group's first separator, which depends on GPS /
    // PA / TGXL / PGXL (shown per radio by their own code).
    applyBottomPanelLayout();
    // Build 832: the station name re-centred on every resize of the bar.
    m_statusBarContainer->installEventFilter(new BarResizeWatcher(m_statusBarContainer, [this] {
        layoutBottomCenter();
    }));
    {
        auto* bottomTimer = new QTimer(m_statusBarContainer);
        bottomTimer->setInterval(250);
        connect(bottomTimer, &QTimer::timeout, this, [this] { applyBottomPanelLayout(); });
        bottomTimer->start();
    }
    updateStatusBarMinimumWidth();
    updateBandStackIndicator();

    // S History Markers expiry — sweeps stale detections once per second
    m_sHistoryExpireTimer = new QTimer(this);
    m_sHistoryExpireTimer->setInterval(1000);
    connect(m_sHistoryExpireTimer, &QTimer::timeout,
            this, &MainWindow::expireSHistoryMarkers);
    m_sHistoryExpireTimer->start();

    setupAetherClock();

    // CNN signal classifier — load model from next to the executable or ~/.config/AetherSDR/
    {
        const QString exeDir  = QCoreApplication::applicationDirPath();
        // GenericConfigLocation + "/AetherSDR" matches the AppSettings convention
        // and avoids the double-nested ~/.config/AetherSDR/AetherSDR/ path that
        // AppConfigLocation produces when both org and app names are "AetherSDR".
        const QString cfgDir  = QStandardPaths::writableLocation(
                                    QStandardPaths::GenericConfigLocation)
                              + AetherSDR::forkDataDir();
        const QString modelFile = QStringLiteral("signal_classifier.onnx");
        QString modelPath;
        if (QFile::exists(exeDir + QLatin1Char('/') + modelFile)) {
            modelPath = exeDir + QLatin1Char('/') + modelFile;
        } else if (QFile::exists(cfgDir + QLatin1Char('/') + modelFile)) {
            modelPath = cfgDir + QLatin1Char('/') + modelFile;
        }
        if (!modelPath.isEmpty()) {
            m_signalClassifier.loadModel(modelPath);
        }
    }
}

// ─── CAT port helpers ─────────────────────────────────────────────────────────

int MainWindow::catPortTargetCount() const
{
    if (!m_radioModel.isConnected()) return 1;
    // Backend-aware, the same number the RX applet's slice tabs take (#5776).
    return ReceiverSlotCount::forCeiling(m_radioModel.maxSlices(), m_radioModel.slices());
}

void MainWindow::applyCatPortCount()
{
    auto& s = AppSettings::instance();
    const bool masterOn = s.value("CatEnabled", "False").toString() == "True";

    for (int i = 0; i < kCatPorts; ++i) {
        if (!catPort(i)) continue;

        const QString prefix = QString("CatPort_%1_").arg(i);
        const bool portEnabled = s.value(prefix + "Enabled", "False").toString() == "True";
        const int  portNum     = s.value(prefix + "Port", "").toInt();
        // A CAT port is a control channel, not a 1:1 mapping to a slice — don't
        // cap how many configured ports start by the radio's receiver count
        // (#3693). Receiver capacity bounds the VFO-letter choices per port
        // (ReceiverSlotCount::catLetters() feeds the applet), not whether a
        // port runs.
        // ANAN port (build 191): a serial endpoint alone also runs the port
        // (Windows COM / Linux tty, CatPort.h); TCP then stays off.
        const QString serial   = CatPort::serialSupported()
                                     ? s.value(prefix + "Serial", "").toString().trimmed()
                                     : QString();
        const bool tcpOk       = portNum >= 1024 && portNum <= 65535;
#ifdef Q_OS_WIN
        const bool shouldRun   = masterOn && portEnabled && (tcpOk || !serial.isEmpty());
#else
        // Build 219: Linux / macOS always have the row's PTY, so an enabled
        // row runs without a TCP port or a serial device ("PTY only").
        const bool shouldRun   = masterOn && portEnabled;
#endif

        if (shouldRun && !catPort(i)->isRunning()) {
            // Re-apply config in case dialect/VFO was changed while stopped
            const CatDialect dial =
                catDialectFromKey(s.value(prefix + "Dialect", "Rigctld").toString());
            catPort(i)->setDialect(dial);
            catPort(i)->setVfoA(s.value(prefix + "VfoA", "0").toInt());
            catPort(i)->setVfoB(s.value(prefix + "VfoB", "-1").toInt());
            catPort(i)->setSerialPort(serial, s.value(prefix + "SerialBaud", "9600").toInt());
            {   // build 1110: PTT by the logger's RTS / DTR
                const QString ptt = s.value(prefix + "SerialPtt", "Off").toString();
                catPort(i)->setPttLine(ptt == QLatin1String("RTS") ? CatPort::PttLine::Rts
                                       : ptt == QLatin1String("DTR") ? CatPort::PttLine::Dtr
                                                                     : CatPort::PttLine::None);
            }
            catPort(i)->start(tcpOk ? static_cast<quint16>(portNum) : quint16(0));
        } else if (!shouldRun && catPort(i)->isRunning()) {
            catPort(i)->stop();
        }
    }

    auto* applet = m_appletPanel ? m_appletPanel->catControlApplet() : nullptr;
    if (applet) {
        applet->setCatEnabled(masterOn);
        // The radio's own count while connected (one letter on a one-receiver
        // radio), every letter when none is (#5776).
        applet->setMaxSlices(ReceiverSlotCount::catLetters(&m_radioModel));
    }
}

void MainWindow::migrateCatSettings()
{
    auto& s = AppSettings::instance();

    // Only migrate if new schema not yet written
    if (s.contains("CatPort_0_Port")) return;

    // Port 0: old rigctld settings
    QString rigPort = s.value("CatTcpPort", "4532").toString();
    bool rigEnabled = s.value("AutoStartRigctld", "False").toString() == "True";
    s.setValue("CatPort_0_Port",    rigPort);
    s.setValue("CatPort_0_Dialect", "Rigctld");
    s.setValue("CatPort_0_VfoA",    "0");
    s.setValue("CatPort_0_VfoB",    "-1");   // rigctld is single-VFO — no VFO B
    s.setValue("CatPort_0_Enabled", rigEnabled ? "True" : "False");

    // Port 1: old SmartCAT settings
    QString catPort = s.value("SmartCatPort", "5001").toString();
    bool catEnabled = s.value("AutoStartCAT", "False").toString() == "True";
    s.setValue("CatPort_1_Port",    catPort);
    s.setValue("CatPort_1_Dialect", "FlexCAT");
    s.setValue("CatPort_1_VfoA",    "0");
    s.setValue("CatPort_1_VfoB",    "1");
    s.setValue("CatPort_1_Enabled", catEnabled ? "True" : "False");

    // Remaining ports: disabled with no port
    for (int i = 2; i < kCatPorts; ++i) {
        const QString pfx = QString("CatPort_%1_").arg(i);
        s.setValue(pfx + "Port",    "");
        s.setValue(pfx + "Dialect", "FlexCAT");
        s.setValue(pfx + "VfoA",    "0");
        s.setValue(pfx + "VfoB",    "-1");
        s.setValue(pfx + "Enabled", "False");
    }

    // Master enable: on if either old server was enabled
    s.setValue("CatEnabled", (rigEnabled || catEnabled) ? "True" : "False");

    s.save();
}

void MainWindow::adjustCatPortCounts(bool connected)
{
    Q_UNUSED(connected)
    applyCatPortCount();
}

// ─── Theme ────────────────────────────────────────────────────────────────────

void MainWindow::applyDarkTheme()
{
    applyAppTheme(this);
}

// ─── Radio/model event handlers ───────────────────────────────────────────────

// Build 223 (operator, 09.11: transmit only on the amateur bands, taken from
// the band plan). The active plan's segments, merged into bands: segments
// closer than 25 kHz join (a plan leaves small unassigned gaps inside a band,
// e.g. 29.51-29.52 MHz), so a band is one region from its lowest to its
// highest segment. Sent to the ANAN backend, which refuses to key and holds
// the TX frequency outside them.
void MainWindow::pushTxBandsToBackend()
{
    if (!m_bandPlanMgr || !m_radioModel.isConnected()
        || !m_radioModel.backendDeclaresExtension(QStringLiteral("hl2")))
        return;
    std::vector<std::pair<double, double>> segs;
    for (const auto& s : m_bandPlanMgr->segments())
        if (s.highMhz > s.lowMhz)
            segs.emplace_back(s.lowMhz * 1e6, s.highMhz * 1e6);
    std::sort(segs.begin(), segs.end());
    constexpr double kJoinHz = 25'000.0;
    std::vector<std::pair<double, double>> bands;
    for (const auto& seg : segs) {
        if (!bands.empty() && seg.first <= bands.back().second + kJoinHz)
            bands.back().second = std::max(bands.back().second, seg.second);
        else
            bands.push_back(seg);
    }
    QVariantList list;
    for (const auto& [lo, hi] : bands)
        list << QVariant(QVariantList{std::round(lo), std::round(hi)});
    QVariantMap arg;
    arg.insert(QStringLiteral("bands"), list);
    arg.insert(QStringLiteral("plan"), m_bandPlanMgr->activePlanName());
    m_radioModel.invokeBackendExtension(QStringLiteral("hl2"), QStringLiteral("tx.bands"), 0, arg);
}

void MainWindow::onConnectionStateChanged(bool connected)
{
    if (m_shuttingDown) {
        return;
    }

    // A completed connect clears the auto-connect attempt count for that radio;
    // a drop settles any attempt still recorded as in flight. Both go through
    // one place so the count cannot leak across sessions.
    noteAutoConnectFinished(connected);

    // ANAN-100D port: the title bar's connection status.
    if (connected) {
        m_linkLostClock.invalidate();
        m_waitForUserStart = false;   // build 268: started; reconnects stay automatic
        setLinkState(LinkState::Connected, radioLinkLabel(m_radioModel.lastRadioInfo()));
        pushTxBandsToBackend();
        // Build 227: band memory (MainWindow_Wiring.cpp, ananBandMemTick).
        if (!m_radioModel.usesFlexCommandPlane()) {
            if (!m_ananBandMemTimer) {
                m_ananBandMemTimer = new QTimer(this);
                m_ananBandMemTimer->setInterval(500);
                connect(m_ananBandMemTimer, &QTimer::timeout, this, &MainWindow::ananBandMemTick);
            }
            m_ananBandMem.clear();
            m_ananBandMemTimer->start();
        }
        // Build 295: no own-noise capture to remind of (maybeShowOwnNoiseHint).
    } else if (m_userDisconnected) {
        setLinkState(LinkState::UserDisconnected);
    } else if (m_radioModel.family() == QLatin1String("anan")) {
        m_linkLostClock.start();
        setLinkState(LinkState::Lost);
    } else {
        setLinkState(LinkState::Searching);
    }

    if (!connected) {
        m_connectSliceEnumeration.cancelArm();
    }

    m_connPanel->setConnected(connected);
    updateExperimentalRadioSupport(connected);

    // Band/segment zoom reads the declared RadioCapabilities::panZoomModes
    // (FlexBackend engages it; others set nullopt), not a family check or
    // hasCommandPlane() (the sim owns a RadioConnection but has no
    // band_zoom=/segment_zoom=). Re-evaluated on every connect and disconnect,
    // since backendCapabilities() reflects only the current radio.
    if (m_panStack) {
        // One predicate with the command paths in MainWindow_Shortcuts.cpp, so
        // "the button is grey" and "the keystroke is refused" cannot drift
        // apart on the capability (PanZoomModeGate.h).
        const bool zoomAvailable = AetherSDR::bandSegmentZoomAvailable(
            connected, m_radioModel.backendCapabilities().panZoomModes.has_value());
        const bool edgeTaperEnabled =
            connected && m_radioModel.backendCapabilities().hasDdcPanEdgeRolloff;
        const bool backendAverages =
            m_radioModel.backendCapabilities().backendPanAveraging.has_value();
        for (auto* applet : m_panStack->allApplets()) {
            if (applet && applet->spectrumWidget()) {
                applet->spectrumWidget()->setBandSegmentZoomAvailable(zoomAvailable);
                applet->spectrumWidget()->setPanEdgeTaperEnabled(edgeTaperEnabled);
                applet->spectrumWidget()->setClientFftSmoothingEnabled(
                    AetherSDR::clientFftSmoothingEnabled(connected, backendAverages));
            }
        }
        // The span declaration belongs to the radio just (dis)connected, so
        // the one-control-per-span placement is re-derived here too (#5750).
        syncPanSpanControlPlacement();
    }

    // Pause/resume the discovery re-bind loop in step with the connection
    // lifecycle.  Without this the 5-second close()+bind() churn ran for the
    // whole session on routed/VPN ("Connect by IP") sessions, where UDP
    // broadcasts never reach the client by design (#3420).  Routed and
    // SmartLink/WAN sessions cannot receive local broadcasts at all, so flag
    // them as "remote" to fully quiesce discovery rather than just pausing the
    // re-bind churn.
    const bool remoteConnection =
        m_radioModel.isWan() || m_radioModel.lastRadioInfo().isRouted;
    m_discovery.setConnected(connected, remoteConnection);

    if (connected) {
        m_terminalConnectionError.clear();
        m_suppressStartupPanLayoutRearrange = false;
        // #4558: open the last-session DAX restore window for this connect's
        // slice enumeration only (see DaxRestorePolicy.h). The primary close is
        // the first live slice removal; the settle timer is belt-and-braces for
        // a session that never removes one, and 10 s clears a slow WAN/SmartLink
        // status trickle with a wide margin. The generation it carries keeps a
        // previous connect's pending timeout from closing this window.
        m_daxRestore.onConnected();
        const int daxGen = m_daxRestore.generation();
        QTimer::singleShot(10000, this, [this, daxGen]() {
            m_daxRestore.onSettleTimeout(daxGen);
        });
        m_layoutRestoreUntilMs = kPanLayoutRestoreWaitingForFirstPan;
        m_radioInfoLabel->setText(m_radioModel.model());
        m_radioVersionLabel->setText(statusBarVersionText(
            m_radioModel.versionLabel(), m_radioModel.version()));
        refreshRadioIdentityLabels();
        setStatusBarStationText(m_stationLabel, m_radioModel.nickname());
        updateStatusBarMinimumWidth();
        m_connStatusLabel->setText("Connected");
        m_connPanel->setStatusText("Connected");

        // Slice tab toggle is initialized from infoChanged when radio
        // reports its actual slice capacity (#1278).

        // Show DIV button on dual-SCU radios (ModelCapabilities table, Principle I)
        {
            const bool divAllowed = m_radioModel.isDiversityAllowed();
            // Set diversity allowed on all existing VFO widgets (including Slice A at startup) (#1503)
            if (m_panStack) {
                for (auto* pan : m_radioModel.panadapters()) {
                    if (auto* sw = m_panStack->spectrum(pan->panId())) {
                        for (auto* slice : m_radioModel.slices()) {
                            if (auto* vfo = sw->vfoWidget(slice->sliceId())) {
                                vfo->setDiversityAllowed(divAllowed);
                            }
                        }
                    }
                }
            }
        }
        // Only start the local RX audio sink if the user wants audio routed
        // to the PC. TCI clients get RX audio via DAX (#1331), not
        // remote_audio_rx, so PC Audio off means no stream and no sink.
        // The PC Audio toggle handler starts/stops the sink when the user
        // flips it.
        // Always sync the button to the setting here so any divergence
        // (e.g. from a profile load before connect) is corrected (#1536).
        {
            const bool pcAudio = AppSettings::instance().value("PcAudioEnabled", "True").toString() == "True";
            m_titleBar->setPcAudioEnabled(pcAudio);
            if (pcAudio)
                audioStartRx();
        }
        updateNr2Availability();  // Disable NR2 if connected via SmartLink/Opus (#1597)
        // TX audio stream will start when the radio assigns a stream ID
        // Auto-hide the connection dialog on successful connect
        m_connPanel->hide();

        // Close reconnect dialog if it was showing
        if (m_reconnectDlg) {
            QDialog* reconnectDialog = m_reconnectDlg;
            m_reconnectDlg = nullptr;
            reconnectDialog->close();
            reconnectDialog->deleteLater();
        }

        // Load band stack bookmarks for this radio
        BandStackSettings::instance().load();
        // Prune expired entries on startup
        int expiryMin = BandStackSettings::instance().autoExpiryMinutes();
        if (expiryMin > 0) {
            qint64 maxAge = static_cast<qint64>(expiryMin) * 60 * 1000;
            BandStackSettings::instance().removeExpiredEntries(
                m_radioModel.settingsScope(), maxAge);
        }
        BandStackPanel* bandStackPanel =
            m_panStack ? m_panStack->bandStackPanel() : nullptr;
        if (bandStackPanel) {
            // Apply saved UI preferences to the panel
            bandStackPanel->setGrouped(BandStackSettings::instance().groupByBand());
            bandStackPanel->setAutoExpiryMinutes(expiryMin);
            bandStackPanel->setAutoSaveDwellSeconds(
                BandStackSettings::instance().autoSaveDwellSeconds());
        }

        // 5-second grace window after connect — suppresses an auto-save fire
        // while the radio finishes pushing initial slice/pan state.
        m_bsConnectGraceUntilMs = QDateTime::currentMSecsSinceEpoch() + 5000;
        if (bandStackPanel) {
            bandStackPanel->loadBookmarks(
                m_radioModel.settingsScope(), m_bandPlanMgr);
        }
        refreshMemoryBrowsePanel();
        updateBandStackIndicator();

        // Start the auto-expiry timer now that we have a radio to prune for
        if (m_bsExpiryTimer && !m_bsExpiryTimer->isActive())
            m_bsExpiryTimer->start();

        // Re-apply the CAT port states and size the VFO letters to this radio.
        applyCatPortCount();
#ifdef HAVE_WEBSOCKETS
        // Auto-start TCI WebSocket server if enabled
        if (AppSettings::instance().value("AutoStartTCI", "False").toString() == "True") {
            if (tciServer() && !tciServer()->isRunning()) {
                int tciPort = AppSettings::instance().value("TciPort", "50001").toInt();
                tciServer()->start(static_cast<quint16>(tciPort));
                qDebug() << "AutoStart: TCI on port" << tciPort
                         << " running=" << tciServer()->isRunning();
            }
            // Only light up the Enable button if the server actually bound —
            // otherwise the UI shows a green "Enable" while the port is in use.
            if (m_appletPanel && m_appletPanel->tciApplet())
                m_appletPanel->tciApplet()->setTciEnabled(
                    tciServer() && tciServer()->isRunning());
        }
#endif
        // Populate XVTR bands after radio status settles, and refresh
        // whenever XVTR config changes (add/remove/rename). (#571)  Also
        // pushes the radio's built-in transverter capabilities so the
        // band menu surfaces 4m/2m on FLEX-6500 / FLEX-6700 (#695).
        auto refreshXvtr = [this]() {
            if (m_shuttingDown || !m_panStack || !m_radioModel.isConnected()) {
                return;
            }
            QVector<SpectrumOverlayMenu::XvtrBand> xvtrBands;
            for (const auto& x : m_radioModel.xvtrList()) {
                if (x.isValid)
                    xvtrBands.append({x.name, x.rfFreq, QString("X%1").arg(x.index)});
            }
            const ModelCapabilities caps = m_radioModel.capabilities();
            const QVector<DeclaredBandRange> declaredBandRanges =
                m_radioModel.backendCapabilities().declaredBandRanges;
            const QStringList declaredBands = m_radioModel.declaredBands();
            for (auto* applet : m_panStack->allApplets()) {
                auto* menu = applet->spectrumWidget()->overlayMenu();
                menu->setRadioCapabilities(caps);
                menu->setDeclaredBands(declaredBands, declaredBandRanges);
                menu->setXvtrBands(xvtrBands);
                applyTuningRangeToOverlayMenu(menu);
                applyNotchCapabilities(applet->spectrumWidget());
                applyRadioSideDspToPanDisplay(applet->spectrumWidget());
            }
        };
        QTimer::singleShot(2000, this, refreshXvtr);
        connect(&m_radioModel, &RadioModel::infoChanged, this, refreshXvtr);

        // Apply saved display settings after panadapter is created
        m_displaySettingsPushed = false;

#if defined(Q_OS_MACOS) || defined(HAVE_PIPEWIRE)
        // Delay DAX bridge start until RadioModel's SmartConnect sequence
        // is fully complete (streams created, UDP bound, slices discovered).
        // Auto-start DAX bridge if enabled in settings.
        // Starting too early causes our mic_selection=PC and dax=1 to be
        // overridden by RadioModel's own setup, and DAX stream IDs won't
        // be registered in PanadapterStream yet.
        if (AppSettings::instance().value("AutoStartDAX", "False").toString() == "True") {
            QTimer::singleShot(3000, this, [this]() {
                if (startDax() && m_appletPanel && m_appletPanel->daxApplet())
                    m_appletPanel->daxApplet()->setDaxEnabled(true);
            });
        }
#endif
        scheduleDigitalVoiceAutoStart();
        // Auto-connect DX cluster if enabled
        {
            auto& cs = AppSettings::instance();
            if (cs.value("DxClusterAutoConnect", "False").toString() == "True") {
                QString host = cs.value("DxClusterHost", "dxc.nc7j.com").toString();
                quint16 cPort = static_cast<quint16>(cs.value("DxClusterPort", 7300).toInt());
                QString call = cs.value("DxClusterCallsign").toString();
                if (!call.isEmpty() && !m_dxCluster->isConnected())
                    QMetaObject::invokeMethod(m_dxCluster, [=, this] { m_dxCluster->connectToCluster(host, cPort, call); });
            }
            // Auto-connect RBN if enabled
            if (cs.value("RbnAutoConnect", "False").toString() == "True") {
                QString host = cs.value("RbnHost", "telnet.reversebeacon.net").toString();
                quint16 rPort = static_cast<quint16>(cs.value("RbnPort", 7000).toInt());
                QString call = cs.value("RbnCallsign").toString();
                if (call.isEmpty())
                    call = cs.value("DxClusterCallsign").toString();
                if (!call.isEmpty() && !m_rbnClient->isConnected())
                    QMetaObject::invokeMethod(m_rbnClient, [=, this] { m_rbnClient->connectToCluster(host, rPort, call); });
            }
            // Auto-start WSJT-X listener if enabled
            if (cs.value("WsjtxAutoStart", "False").toString() == "True") {
                QString wAddr = cs.value("WsjtxAddress", "224.0.0.1").toString();
                quint16 wPort = static_cast<quint16>(cs.value("WsjtxPort", 2237).toInt());
                if (!m_wsjtxClient->isListening())
                    QMetaObject::invokeMethod(m_wsjtxClient, [=, this] { m_wsjtxClient->startListening(wAddr, wPort); });
            }
            // Auto-start SpotCollector listener if enabled
            if (cs.value("SpotCollectorAutoStart", "False").toString() == "True") {
                quint16 scPort = static_cast<quint16>(cs.value("SpotCollectorPort", 9999).toInt());
                if (!m_spotCollectorClient->isListening())
                    QMetaObject::invokeMethod(m_spotCollectorClient, [=, this] { m_spotCollectorClient->startListening(scPort); });
            }
            // Auto-start POTA polling if enabled
            if (cs.value("PotaAutoStart", "False").toString() == "True") {
                int pInterval = cs.value("PotaPollInterval", 60).toInt();
                if (!m_potaClient->isPolling())
                    QMetaObject::invokeMethod(m_potaClient, [=, this] { m_potaClient->startPolling(pInterval); });
            }
            // Auto-start N1MM/DXLog spot listener if enabled (#2906)
            if (cs.value("N1MMSpotAutoStart", "False").toString() == "True") {
                quint16 nPort = static_cast<quint16>(cs.value("N1MMSpotPort", 12060).toInt());
                if (!m_n1mmSpotClient->isListening())
                    QMetaObject::invokeMethod(m_n1mmSpotClient, [=, this] { m_n1mmSpotClient->startListening(nPort); });
            }
#ifdef HAVE_WEBSOCKETS
            // Auto-start FreeDV Reporter if enabled
            if (cs.value("FreeDvAutoStart", "False").toString() == "True") {
                if (!m_freedvClient->isConnected())
                    QMetaObject::invokeMethod(m_freedvClient, [this] { m_freedvClient->startConnection(); });
            }
#endif
            // Propagate auto-reconnect setting to all peripheral connections
            const bool autoReconnect = PeripheralSettings::autoReconnect();
            m_tgxlConn.setAutoReconnect(autoReconnect);
            m_pgxlConn.setAutoReconnect(autoReconnect);
            m_antennaGenius.setAutoReconnect(autoReconnect);

            // Auto-connect peripherals with manual IPs (#914)
            QString tgxlIp = cs.value("TGXL_ManualIp", "").toString();
            if (!tgxlIp.isEmpty() && !m_tgxlConn.isConnected()
                && PeripheralSettings::autoConnect(QStringLiteral("tgxl"))) {
                quint16 tgxlPort = static_cast<quint16>(cs.value("TGXL_ManualPort", "9010").toInt());
                if (!m_tgxlConn.isConnecting() && !m_tgxlConn.isAuthBlocked()) {
                    m_tgxlConn.autoConnectToTgxl(tgxlIp, tgxlPort);
                }
            }
            QString pgxlIp = cs.value("PGXL_ManualIp", "").toString();
            if (!pgxlIp.isEmpty() && !m_pgxlConn.isConnected()
                && PeripheralSettings::autoConnect(QStringLiteral("pgxl"))) {
                quint16 pgxlPort = static_cast<quint16>(cs.value("PGXL_ManualPort", "9008").toInt());
                if (!m_pgxlConn.isConnecting() && !m_pgxlConn.isAuthBlocked()) {
                    m_pgxlConn.autoConnectToPgxl(pgxlIp, pgxlPort);
                }
            }
            // If SS_ManualIp is set, connect to ShackSwitch immediately using a
            // synthetic serial so device-type detection works from the start.
            // This bypasses the UDP discovery race condition entirely.
            QString ssIp = cs.value("SS_ManualIp", "").toString();
            if (!ssIp.isEmpty() && !m_antennaGenius.isConnected()
                && PeripheralSettings::autoConnect(QStringLiteral("shackswitch"))
                && !m_antennaGenius.isConnecting()
                && !m_antennaGenius.isAuthBlockedFor(ssIp, 9007)) {
                AgDeviceInfo ssInfo;
                ssInfo.ip         = QHostAddress(ssIp);
                ssInfo.port       = 9007;
                ssInfo.serial     = QStringLiteral("ShackSwitch-manual");
                ssInfo.name       = QStringLiteral("ShackSwitch");
                ssInfo.radioPorts = 1;  // ShackSwitch is always single-radio
                m_antennaGenius.connectToDevice(ssInfo);
            }

            // Delay AG manual connect by 7s so UDP discovery can run first.
            // If ShackSwitch already connected above, isConnected() = true → skips.
            // A real AG (no UDP broadcast, no SS_ManualIp) still connects after delay.
            QString agIp = cs.value("AG_ManualIp", "").toString();
            if (!agIp.isEmpty() && PeripheralSettings::autoConnect(QStringLiteral("ag"))) {
                quint16 agPort = static_cast<quint16>(cs.value("AG_ManualPort", "9007").toInt());
                if (m_agManualConnectTimer) {
                    m_agManualConnectTimer->stop();
                    m_agManualConnectTimer->deleteLater();
                    m_agManualConnectTimer = nullptr;
                }
                m_agManualConnectTimer = new QTimer(this);
                m_agManualConnectTimer->setSingleShot(true);
                connect(m_agManualConnectTimer, &QTimer::timeout, this, [this, agIp, agPort]() {
                    m_agManualConnectTimer = nullptr;
                    if (m_radioModel.isConnected() && !m_antennaGenius.isConnected()
                        && !m_antennaGenius.isConnecting()
                        && PeripheralSettings::autoConnect(QStringLiteral("ag"))
                        && !m_antennaGenius.isAuthBlockedFor(agIp, agPort)) {
                        m_antennaGenius.connectToAddress(agIp, agPort);
                    }
                });
                m_agManualConnectTimer->start(7000);
            }
        }
#ifdef HAVE_HIDAPI
        updateTMate2Status();
#endif
    } else {
        stopDigitalVoiceService(false);

        // #4558: the restore window cannot span a disconnect — the next connect
        // reopens it for its own enumeration. Disconnect teardown does not emit
        // sliceRemoved, so without this the window would stay armed until the
        // settle timer happened to fire.
        m_daxRestore.onDisconnected();

        // Radio disconnected: re-apply the CAT port states, and offer every
        // VFO letter again (ReceiverSlotCount::catLetters with no radio).
        applyCatPortCount();

        if (m_layoutRestoreTimer) {
            m_layoutRestoreTimer->stop();
        }
        m_suppressStartupPanLayoutRearrange = false;
        m_layoutRestoreUntilMs = 0;
        if (m_appletPanel) {
            m_appletPanel->clearSliceButtons();
        }

        // A disconnect the operator asked for is not a lost link.  The miss
        // timer would otherwise keep counting against a radio we stopped
        // talking to and raise the red link alarm on an idle tab ~4.5 s later.
        // An unexpected drop leaves both alone so the alarm still shows.
        if (m_userDisconnected) {
            if (m_heartbeatMissTimer) m_heartbeatMissTimer->stop();
            if (m_titleBar) m_titleBar->clearLinkAlarm();
            m_lastSessionTab = {};
            scheduleRadioTabRefresh();
        }

        const bool reconnectWan = !m_userDisconnected && m_radioModel.isWan()
            && !m_pendingWanRadio.serial.isEmpty();
        if (reconnectWan && !m_wanReconnectTimer.isActive()) {
            m_wanReconnectAttemptInProgress = false;
            m_wanReconnectTimer.start();
        }

        if (m_agManualConnectTimer) {
            m_agManualConnectTimer->stop();
            m_agManualConnectTimer->deleteLater();
            m_agManualConnectTimer = nullptr;
        }
        QMetaObject::invokeMethod(m_dxCluster, [=, this] { m_dxCluster->disconnect(); });
        QMetaObject::invokeMethod(m_rbnClient, [=, this] { m_rbnClient->disconnect(); });
        QMetaObject::invokeMethod(m_wsjtxClient, [=, this] { m_wsjtxClient->stopListening(); });
        QMetaObject::invokeMethod(m_spotCollectorClient, [=, this] { m_spotCollectorClient->stopListening(); });
        QMetaObject::invokeMethod(m_potaClient, [=, this] { m_potaClient->stopPolling(); });
#ifdef HAVE_WEBSOCKETS
        QMetaObject::invokeMethod(m_freedvClient, [this] { m_freedvClient->stopConnection(); });
#endif
        const bool terminalConnectionFailure = !m_terminalConnectionError.isEmpty();
        m_connStatusLabel->setText(terminalConnectionFailure ? "Error" : "Disconnected");
        m_radioInfoLabel->setText("");
        m_radioVersionLabel->setText("");
        m_radioManufacturer.clear();
        refreshRadioIdentityLabels();
        setStatusBarStationText(m_stationLabel, QStringLiteral("N0CALL"));
        updateStatusBarMinimumWidth();
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_tnfIndicator, "QLabel { color: {{color.background.2}}; font-weight: bold; font-size: 24px; }");
        m_tnfIndicator->setToolTip(buildTnfTooltip(m_radioModel.tnfModel()));
        if (auto* bandStackPanel = m_panStack ? m_panStack->bandStackPanel() : nullptr) {
            bandStackPanel->clear();
        }
        if (m_bsExpiryTimer && m_bsExpiryTimer->isActive())
            m_bsExpiryTimer->stop();
        if (m_bsAutoSaveTimer && m_bsAutoSaveTimer->isActive())
            m_bsAutoSaveTimer->stop();
        if (m_panStack) {
            setBandStackPanelVisible(false);
        }
        refreshMemoryBrowsePanel();
        updateBandStackIndicator();
        m_tgxlContainer->setVisible(false);
        m_tgxlSeparator->setVisible(false);
        m_tgxlConn.disconnect();
        m_pgxlConn.disconnect();
        m_pgxlContainer->setVisible(false);
        m_pgxlSeparator->setVisible(false);
        updateStatusBarMinimumWidth();
        m_txIndicator->setStyleSheet("QLabel { color: rgba(255,255,255,128); font-weight: bold; font-size: 21px; }");
        m_txIndicator->setText("TX");
        m_connPanel->setStatusText(
            terminalConnectionFailure
                ? tr("Error: %1").arg(m_terminalConnectionError)
                : tr("Not connected"));
#ifdef HAVE_HIDAPI
        // Safety: if latched PTT was active when the radio dropped, the radio is
        // now TX-off regardless.  Reset the latch flag so it stays in sync with
        // the radio's actual state on reconnect. (#3323)
        if (m_rc28PttLatched) {
            m_rc28PttLatched = false;
        }
        updateTMate2Status();
#endif
#if defined(Q_OS_MACOS) || defined(HAVE_PIPEWIRE)
        stopDax();
#endif
        audioStopRx();
        audioStopTx();
        // Clear the cached DAX-TX stream id on connection loss. RadioModel already
        // resets its own dax_tx state on disconnect, but AudioEngine::m_txStreamId
        // was left holding the OLD id — so after a reconnect the AX.25 modem's
        // "create the stream only if txStreamId()==0" guard saw a stale non-zero
        // id, skipped ensureDaxTxStream(), and pumped modem audio to a dead stream
        // (bare carrier, no modulation). Resetting it here makes the next transmit
        // re-create the DAX-TX stream on the new connection.
        if (m_audio)
            m_audio->setTxStreamId(0);

        for (auto it = m_panDisplayStatusConnections.cbegin();
             it != m_panDisplayStatusConnections.cend(); ++it) {
            for (const QMetaObject::Connection& connection : it.value()) {
                QObject::disconnect(connection);
            }
        }
        m_panDisplayStatusConnections.clear();
        m_adaptiveThrottleActive = false;
        m_adaptiveFpsCap = 0;  // clear cap alongside throttle flag — see #2829 review

        // Clear spectrum/waterfall so the display doesn't look frozen
        if (m_panStack) {
            for (auto* applet : m_panStack->allApplets()) {
                if (applet && applet->spectrumWidget()) {
                    applet->spectrumWidget()->clearDisplay();
                }
            }
        }

        setPanadapterConnectionAnimation(
            !m_userDisconnected && !terminalConnectionFailure,
            "Reconnecting to radio…");

        if (terminalConnectionFailure) {
            showConnectionDialog();
        }

        // ANAN-100D port: no modal prompt for the ANAN -- discovery reconnects
        // it as soon as it answers again, and the title bar says so.
        const bool ananSession =
            m_radioModel.family() == QLatin1String("anan");
        // Show reconnect dialog on unexpected disconnect (only one at a time)
        if (!ananSession && !m_userDisconnected && !m_reconnectDlg
            && !m_radioModel.radioWakeActive()) {
            const bool frameless = framelessWindowEnabled();
            m_reconnectDlg = new QDialog(this);
            m_reconnectDlg->setWindowTitle(tr("Radio Disconnected"));
            m_reconnectDlg->setWindowFlag(Qt::FramelessWindowHint, frameless);
            m_reconnectDlg->setModal(false);
            m_reconnectDlg->setFixedSize(400, 150);
            AetherSDR::ThemeManager::instance().applyStyleSheet(m_reconnectDlg, "QDialog { background: {{color.background.0}}; border: 1px solid {{color.background.1}}; }"
                "QLabel { color: {{color.text.primary}}; background: transparent; }"
                "QLabel#reconnectTitle { color: {{color.text.primary}}; font-size: 16px; font-weight: bold; }"
                "QLabel#reconnectBody { color: {{color.text.secondary}}; font-size: 12px; }"
                "QPushButton { background: {{color.background.2}}; border: 1px solid {{color.background.2}}; "
                "border-radius: 3px; color: {{color.text.primary}}; font-size: 12px; "
                "font-weight: bold; padding: 6px 20px; }"
                "QPushButton:hover { background: {{color.background.1}}; }");

            auto* root = new QVBoxLayout(m_reconnectDlg);
            root->setContentsMargins(0, 0, 0, 0);
            root->setSpacing(0);

            auto* titleBar = new FramelessWindowTitleBar(tr("Radio Disconnected"), m_reconnectDlg);
            titleBar->setObjectName(QStringLiteral("framelessWindowTitleBar"));
            titleBar->setVisible(frameless);
            root->addWidget(titleBar);

            auto* content = new QWidget(m_reconnectDlg);
            auto* layout = new QVBoxLayout(content);
            layout->setObjectName(QStringLiteral("reconnectDialogBodyLayout"));
            layout->setContentsMargins(18, frameless ? 14 : 16, 18, 16);
            layout->setSpacing(8);
            layout->setAlignment(Qt::AlignCenter);

            auto* title = new QLabel(tr("Connection to the radio was lost"), content);
            title->setObjectName(QStringLiteral("reconnectTitle"));
            title->setAlignment(Qt::AlignCenter);
            layout->addWidget(title);

            auto* body = new QLabel(tr("AetherSDR is attempting to reconnect automatically."), content);
            body->setObjectName(QStringLiteral("reconnectBody"));
            body->setAlignment(Qt::AlignCenter);
            body->setWordWrap(true);
            layout->addWidget(body);

            auto* dismissBtn = new QPushButton(tr("Disconnect"), content);
            dismissBtn->setFixedWidth(120);
            dismissBtn->setCursor(Qt::PointingHandCursor);
            layout->addWidget(dismissBtn, 0, Qt::AlignCenter);
            root->addWidget(content, 1);
            QDialog* reconnectDialog = m_reconnectDlg;
            connect(reconnectDialog, &QDialog::finished, this, [this, reconnectDialog](int) {
                if (m_reconnectDlg == reconnectDialog) {
                    m_reconnectDlg = nullptr;
                }
                reconnectDialog->deleteLater();
            });
            connect(dismissBtn, &QPushButton::clicked, this, [this]() {
                m_userDisconnected = true;
                m_wanReconnectTimer.stop();
                m_wanReconnectAttemptInProgress = false;
                setPanadapterConnectionAnimation(false);
                if (m_reconnectDlg) {
                    m_reconnectDlg->close();
                }
                auto& s = AppSettings::instance();
                s.remove("LastConnectedRadioSerial");
                s.remove("LastRoutedRadioIp");
                s.save();
                showConnectionDialog();
            });
            m_reconnectDlg->show();
        }
    }
}

void MainWindow::onConnectionError(const QString& msg)
{
    // A failed auto-connect must count, or the retry is unbounded — see
    // maybeAutoConnectToDiscoveredRadio(). Done here rather than in that slot
    // because this is the only place a connect is known to have ended badly.
    noteAutoConnectFinished(false);
    // A late error from a session that has since recovered (the transport
    // re-raised the link) must not overwrite "connected".
    if (!m_userDisconnected && !m_radioModel.isConnected())
        setLinkState(LinkState::Failed, tr("Connection failed: %1").arg(msg));
    m_connPanel->setStatusText("Error: " + msg);
    m_connStatusLabel->setText("Error");
    statusBar()->showMessage("Connection error: " + msg, 5000);
    if (!m_reconnectDlg)
        setPanadapterConnectionAnimation(false);
}

void MainWindow::onWanCertFingerprintMismatch(const QString& host,
                                              const QString& expectedHex,
                                              const QString& presentedHex)
{
    // Phase 2 of GHSA-wfx7-w6p8-4jr2 (#2951). The WAN handshake is
    // paused — no wan validate has been sent. Block here on a modal
    // for the operator's decision, then route accept/reject back
    // through RadioModel to the underlying WanConnection.
    //
    // Display formatting: insert a colon every two hex chars so the
    // 64-char SHA-256 is scannable. The radio nickname isn't reliably
    // available at this point in the handshake, so we use the host
    // string (IP or hostname) as the user-facing identifier.
    auto pretty = [](QString hex) {
        hex = hex.toLower();
        QString out;
        out.reserve(hex.size() + hex.size() / 2);
        for (int i = 0; i < hex.size(); ++i) {
            if (i > 0 && (i % 2 == 0)) out.append(':');
            out.append(hex.at(i));
        }
        return out;
    };

    QMessageBox box(this);
    box.setIcon(QMessageBox::Warning);
    box.setWindowTitle(tr("SmartLink certificate changed"));
    box.setText(tr("<b>Certificate changed for %1</b>").arg(host.toHtmlEscaped()));
    box.setInformativeText(tr(
        "<p><b>Expected (pinned):</b><br/><tt>%1</tt></p>"
        "<p><b>Presented:</b><br/><tt>%2</tt></p>"
        "<p>This may be normal (radio firmware update, replaced radio) "
        "or it may indicate a man-in-the-middle attack on the SmartLink "
        "session.</p>"
        "<p>Accept only if you recently updated firmware, replaced the "
        "radio, or otherwise expect the certificate to change.</p>")
        .arg(pretty(expectedHex), pretty(presentedHex)));
    auto* acceptBtn = box.addButton(tr("Accept new certificate"),
                                    QMessageBox::AcceptRole);
    auto* rejectBtn = box.addButton(tr("Reject and disconnect"),
                                    QMessageBox::RejectRole);
    box.setDefaultButton(rejectBtn);
    box.exec();

    if (box.clickedButton() == acceptBtn) {
        statusBar()->showMessage(
            tr("SmartLink certificate updated for %1").arg(host), 4000);
        m_radioModel.acceptPresentedWanCert();
        // If the Radio Setup dialog is open with the SmartLink tab
        // showing, the just-updated pin needs to surface in the table
        // without requiring the operator to close+re-open the tab.
        if (m_radioSetupDialog)
            m_radioSetupDialog->refreshPinnedCertsTable();
    } else {
        statusBar()->showMessage(
            tr("SmartLink certificate rejected for %1").arg(host), 5000);
        m_radioModel.rejectPresentedWanCert();
    }
}

void MainWindow::onRadioMessage(const QString& text, MessageSeverity severity)
{
    // Info messages (e.g. "Client connected from IP …") are routine multi-
    // client notices that the radio sends on every connect / disconnect —
    // they're documented as silent-log in SmartSDR.  Show a status-bar
    // toast instead of a modal popup so the operator notices without an
    // interruptive dialog.  Interlock M-messages are log-only here because
    // the interlock status path already surfaces actionable TX blocks over
    // the panadapter/waterfall.  Other warnings, errors, and fatals are
    // user-actionable and continue to surface as modal QMessageBox to preserve
    // PR #2771's intent for FreeDV/ATU conflicts.  See #2785 for context.
    const bool interlockMessage = text.contains(QStringLiteral("interlock"),
                                                Qt::CaseInsensitive);
    switch (severity) {
    case MessageSeverity::Info:
        qCInfo(lcGui) << "Radio M-message [Info]:" << text;
        if (statusBar())
            statusBar()->showMessage(text, 5000);
        break;
    case MessageSeverity::Warning:
        qCWarning(lcGui) << "Radio M-message [Warning]:" << text;
        if (interlockMessage)
            break;
        FramelessMessageBox::warning(this, tr("Radio"), text);
        break;
    case MessageSeverity::Error:
        qCCritical(lcGui) << "Radio M-message [Error]:" << text;
        if (interlockMessage)
            break;
        FramelessMessageBox::critical(this, tr("Radio — Error"), text);
        break;
    case MessageSeverity::Fatal:
        qCCritical(lcGui) << "Radio M-message [Fatal]:" << text;
        if (interlockMessage)
            break;
        FramelessMessageBox::critical(this, tr("Radio — Fatal"), text);
        break;
    }
}

void MainWindow::setPanadapterConnectionAnimation(bool visible, const QString& label)
{
    const QString nextLabel = label.trimmed().isEmpty()
        ? QStringLiteral("Connecting to radio…")
        : label.trimmed();
    m_panadapterConnectionAnimationVisible = visible;
    m_waitingForFirstPanadapterFrame = visible;
    m_panadapterConnectionAnimationLabel = visible ? nextLabel : QString();

    // The connect is over (connected, failed, cancelled, or the operator hit
    // Disconnect) — so the HL2 setup dialog, which only ever explains a connect,
    // goes with it. This is the safety net that matters: dspSetupFinished is
    // emitted on every path OUT of finishDspSetup, but a backend destroyed
    // mid-build (a family switch) takes its QPointer with it and emits nothing
    // at all. Without this an application-modal window with no Cancel button
    // would be left on screen with nothing able to close it. (#5052)
    if (!visible)
        dismissWdspSetupDialog();

    if (!m_panStack)
        return;

    for (auto* applet : m_panStack->allApplets()) {
        if (!applet)
            continue;
        if (auto* spectrumWidget = applet->spectrumWidget())
            spectrumWidget->setConnectionAnimationVisible(visible, nextLabel);
    }
}

// HL2 first-connect WDSP setup dialog (#5052). Gated on elapsed time: with a
// warm FFTW wisdom cache the DSP build is ~0.5 s, a cold one ~20 s, so the
// dialog is built only if the build is still running when the delay fires.
// No cold-cache predicate exists or could be exact (a cache may lack plans
// for these geometries).
static constexpr int kWdspSetupDialogDelayMs = 1500;

void MainWindow::armWdspSetupDialog()
{
    // CONNECT WINDOW ONLY. A mid-session rebuild opens WDSP channels too — a
    // span change that crosses a sample-rate boundary rebuilds every receiver —
    // and throwing an application-modal window over a radio the operator is
    // working would be far worse than saying nothing. This flag is precisely
    // "a connect is in progress": set before connectToRadio(), cleared when the
    // radio reports connected or the attempt ends.
    if (!m_panadapterConnectionAnimationVisible)
        return;
    if (m_wdspSetupDialog)
        return;   // already up
    if (!m_wdspSetupDelayTimer) {
        m_wdspSetupDelayTimer = new QTimer(this);
        m_wdspSetupDelayTimer->setSingleShot(true);
        connect(m_wdspSetupDelayTimer, &QTimer::timeout,
                this, &MainWindow::showWdspSetupDialog);
    }
    if (m_wdspSetupDelayTimer->isActive())
        return;   // dspSetupProgress fires once per receiver; arm on the first
    m_wdspSetupDelayTimer->start(kWdspSetupDialogDelayMs);
}

void MainWindow::showWdspSetupDialog()
{
    // Re-checked, not assumed: 1500 ms is plenty of time for the connect to have
    // failed or been cancelled out from under the timer.
    if (!m_panadapterConnectionAnimationVisible || m_wdspSetupDialog)
        return;

    const bool frameless = framelessWindowEnabled();
    auto* dlg = new QDialog(this);
    // Stable handle for the automation bridge. Without it a bridge test has to
    // find this window by its localized title text, which breaks on any copy
    // change and in every non-English locale.
    dlg->setObjectName(QStringLiteral("wdspSetupDialog"));
    dlg->setWindowTitle(tr("Setting Up Your Radio"));
    dlg->setWindowFlag(Qt::FramelessWindowHint, frameless);
    // ANAN-100D port: non-modal. It was application-modal only to sit above
    // the connection window (#5052), which no longer exists; connects now also
    // happen on their own (after a lost link), and must not block the window.
    dlg->setWindowModality(Qt::NonModal);
    dlg->setMinimumWidth(460);
    AetherSDR::ThemeManager::instance().applyStyleSheet(dlg,
        "QDialog { background: {{color.background.0}}; border: 1px solid {{color.background.1}}; }"
        "QLabel { color: {{color.text.secondary}}; background: transparent; }"
        "QLabel#wdspSetupTitle { color: {{color.text.primary}}; font-size: 15px; font-weight: bold; }"
        "QProgressBar { text-align: center; font-size: 12px; max-height: 6px;"
        " background: {{color.background.0}}; border: 1px solid {{color.background.1}}; border-radius: 3px; }"
        "QProgressBar::chunk { background: {{color.accent}}; border-radius: 3px; }");

    auto* root = new QVBoxLayout(dlg);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* titleBar = new FramelessWindowTitleBar(tr("Setting Up Your Radio"), dlg);
    titleBar->setObjectName(QStringLiteral("framelessWindowTitleBar"));
    titleBar->setVisible(frameless);
    root->addWidget(titleBar);

    auto* content = new QWidget(dlg);
    auto* body = new QVBoxLayout(content);
    body->setContentsMargins(20, frameless ? 16 : 18, 20, 18);
    body->setSpacing(10);

    auto* title = new QLabel(tr("Your radio is connected"), content);
    title->setObjectName(QStringLiteral("wdspSetupTitle"));
    body->addWidget(title);

    // "Once" is the load-bearing sentence. The cost is genuinely per machine,
    // not per connect (#4775 measured one ~19 s open and 40-175 ms for every
    // rate afterwards), and saying so is what turns a bad first impression into
    // an acceptable one.
    auto* detail = new QLabel(
        // "Up to a minute", not a point estimate. #4775 measured ~19 s on
        // Linux/x86_64; a 4-receiver cold connect on macOS/arm64 measured 47 s.
        // Promising 20 s and taking 47 is how this earns a second "it hung"
        // report — the number has to cover the slow end, not the fast one.
        tr("AetherSDR is tuning its signal processing for this computer. "
           "This takes up to a minute and happens only once — future "
           "connections will be immediate."),
        content);
    detail->setWordWrap(true);
    body->addWidget(detail);

    // INDETERMINATE. dspSetupProgress does carry an (n of m) receiver count, but
    // presenting it as progress would be a lie: #4775 measured 18865 ms for the
    // first receiver and 100/71/39 ms for the rest, so the bar would sit at 1/4
    // for the entire wait and then fill in a tenth of a second. A determinate
    // bar needs a time estimate we do not have.
    auto* progress = new QProgressBar(content);
    progress->setRange(0, 0);
    progress->setTextVisible(false);
    body->addWidget(progress);

    root->addWidget(content);

    // No Cancel button: WDSP's OpenChannel cannot be aborted, so a button that
    // claimed to stop this would be lying. Esc/close still dismiss the window —
    // that only hides the explanation, which beats trapping the operator.
    m_wdspSetupDialog = dlg;
    connect(dlg, &QDialog::finished, this, [this, dlg](int) {
        if (m_wdspSetupDialog == dlg)
            m_wdspSetupDialog = nullptr;
        dlg->deleteLater();
    });
    dlg->show();
}

void MainWindow::dismissWdspSetupDialog()
{
    if (m_wdspSetupDelayTimer)
        m_wdspSetupDelayTimer->stop();
    if (m_wdspSetupDialog) {
        // accept() runs the finished() handler above, which clears the pointer
        // and schedules deletion.
        m_wdspSetupDialog->accept();
    }
}

void MainWindow::wireBackendSeam(IRadioBackend* backend)
{
    if (!backend)
        return;
    // Connections to a PRIOR backend are already gone — Qt drops a connection when
    // either endpoint is destroyed, and RadioModel destroys the old backend before
    // building the new one (teardownBackend/setupBackend on a family switch).
    //
    // We still disconnect explicitly before each connect below, so this helper is
    // idempotent even if called twice for the SAME live backend. That matters
    // because doubling audioFrameReady → feedAudioData makes the engine consume at
    // double rate — the audible scratchy buzz this branch already had to fix once —
    // and Qt::UniqueConnection cannot protect the lambda connects at all.
    disconnect(backend, &IRadioBackend::audioFrameReady, m_audio, nullptr);
    m_directSpeakerFeed.store(false, std::memory_order_release);
    m_directTxFeed.store(false, std::memory_order_release);

    // HL2 only: opening its client-side WDSP chains measures FFTW plans, ~20 s
    // without cached wisdom, so the operator needs a visible explanation. The
    // panadapter animation is hidden behind ConnectionPanel (parented
    // Qt::Dialog, shown until connected), hence a dialog (#5052, #4775).
    if (auto* hl2Backend = dynamic_cast<hl2::Hl2Backend*>(backend)) {
        // Disconnected first, like every other lambda connect in this function:
        // the helper promises to be idempotent for the same live backend, and
        // Qt::UniqueConnection cannot cover a lambda.
        disconnect(hl2Backend, &hl2::Hl2Backend::dspSetupProgress, this, nullptr);
        disconnect(hl2Backend, &hl2::Hl2Backend::dspSetupFinished, this, nullptr);
        connect(hl2Backend, &hl2::Hl2Backend::dspSetupProgress, this,
                [this](const QString&, int, int) { armWdspSetupDialog(); });
        connect(hl2Backend, &hl2::Hl2Backend::dspSetupFinished, this,
                [this] { dismissWdspSetupDialog(); });
        wireDrmBackend(hl2Backend);   // build 237: DRM decoder state -> DRM applet
        // ANAN fork build 373 (operator, 14.11: "work in the interface must not
        // stop the sound"). The loudspeaker audio used to come here through
        // two hops on THIS thread (the backend's mixer, RadioModel's relay)
        // before it was queued to the AudioEngine thread, so anything that
        // held the GUI event loop held the audio. The backend's mixer now
        // runs on a thread of its own and its frames go from there straight
        // to the AudioEngine thread: m_audio is the context object, so the
        // lambda runs on the engine's thread, as the relay's lambda does.
        if (hl2::Hl2AudioMixer* mixer = hl2Backend->audioThreadActive() ? hl2Backend->audioMixer() : nullptr) {
            disconnect(mixer, &hl2::Hl2AudioMixer::speakerFrameReady, m_audio, nullptr);
            connect(mixer, &hl2::Hl2AudioMixer::speakerFrameReady, m_audio,
                    [this](const PcmFrame& pcm) {
                if (m_rxMutedForPlayback) return;   // as the relay: playback mute
                m_audio->feedPcmFrame(pcm);
            });
            // ANAN fork build 599: queued in order with the frames (same
            // sender thread, same context object).
            disconnect(mixer, &hl2::Hl2AudioMixer::rxResumeFromHold, m_audio, nullptr);
            connect(mixer, &hl2::Hl2AudioMixer::rxResumeFromHold, m_audio,
                    [this] { m_audio->dropQueuedRxSilence(); });
            m_directSpeakerFeed.store(true, std::memory_order_release);
            // Build 374: and the other direction. The transmit audio of the
            // computer (microphone, DAX, TCI) went AudioEngine -> this thread
            // -> the modulator's thread; a busy interface starved the
            // modulator (a gap on the air). The mixer object is the context,
            // so the lambda runs on the backend's audio thread, which is
            // joined before the backend's members go.
            disconnect(m_audio, &AudioEngine::txTransportPcmReady, mixer, nullptr);
            connect(m_audio, &AudioEngine::txTransportPcmReady, mixer,
                    [hl2Backend](const QByteArray& pcm, TxAudioSource source,
                                 const TxCoordinator::Context& context) {
                hl2Backend->submitTxAudioDirect(pcm, AudioEngine::DEFAULT_SAMPLE_RATE, source, context);
            });
            m_directTxFeed.store(true, std::memory_order_release);
        }
    }

    // Spectrum seam is not rendered here:
    // RadioModel::onBackendSpectrumFrame re-emits it on the neutral panFeed path
    // that wireDiscovery() renders, which also feeds the adaptive RX filter and
    // S-history markers. One producer, one path.
}

void MainWindow::finishPanadapterConnectionAnimation()
{
    if (!m_waitingForFirstPanadapterFrame || !m_panadapterConnectionAnimationVisible)
        return;

    if (!m_radioModel.isConnected()) {
        return;
    }

    setPanadapterConnectionAnimation(false);
}

void MainWindow::syncMemorySpot(int memoryIndex)
{
    auto it = m_radioModel.memories().constFind(memoryIndex);
    if (it == m_radioModel.memories().constEnd()) {
        removeMemorySpot(memoryIndex);
        return;
    }

    const MemoryEntry& memory = it.value();
    if (memory.freq <= 0.0) {
        removeMemorySpot(memoryIndex);
        return;
    }

    QMap<QString, QString> kvs;
    kvs["callsign"] = memorySpotLabel(memory).replace(' ', QChar(0x7f));
    kvs["rx_freq"] = QString::number(memory.freq, 'f', 6);
    kvs["tx_freq"] = QString::number(memory.freq, 'f', 6);
    kvs["source"] = "Memory";
    kvs["mode"] = memory.mode;
    kvs["color"] = "#FFFFC857";
    const QString comment = memorySpotComment(memory);
    if (!comment.isEmpty())
        kvs["comment"] = QString(comment).replace(' ', QChar(0x7f));

    m_radioModel.spotModel().applySpotStatus(memorySpotId(memoryIndex), kvs);
}

void MainWindow::removeMemorySpot(int memoryIndex)
{
    m_radioModel.spotModel().removeSpot(memorySpotId(memoryIndex));
}

void MainWindow::clearMemorySpotFeed()
{
    QVector<int> ids;
    const auto& spots = m_radioModel.spotModel().spots();
    for (auto it = spots.cbegin(); it != spots.cend(); ++it) {
        if (it.value().source == "Memory")
            ids.append(it.key());
    }
    // Block signals during batch removal to avoid N marker rebuilds (#708)
    m_radioModel.spotModel().blockSignals(true);
    for (int id : ids)
        m_radioModel.spotModel().removeSpot(id);
    m_radioModel.spotModel().blockSignals(false);
    if (!ids.isEmpty())
        emit m_radioModel.spotModel().spotsRefreshed();
}

void MainWindow::rebuildMemorySpotFeed()
{
    for (auto it = m_radioModel.memories().cbegin(); it != m_radioModel.memories().cend(); ++it)
        syncMemorySpot(it.key());
}

void MainWindow::refreshMemoryBrowsePanel()
{
    if (!m_panStack)
        return;
    for (auto* applet : m_panStack->allApplets()) {
        if (!applet)
            continue;
        if (auto* menu = applet->spectrumWidget()->overlayMenu()) {
            menu->setMemories(m_radioModel.memories(), m_radioModel.memoriesWritable());
        }
    }
}

void MainWindow::updateBandStackIndicator()
{
    if (!m_bandStackIndicator || !m_panStack)
        return;

    const bool visible = m_panStack->bandStackPanel()->isVisible();
    m_bandStackIndicator->setPixmap(buildBandStackIndicatorPixmap(visible));
    m_bandStackIndicator->setToolTip(visible ? "Close band stack panel"
                                             : "Open band stack panel");
    StatusIndicator::setCheckedFor(m_bandStackIndicator, visible);
}

bool MainWindow::activateMemorySpot(int memoryIndex, const QString& preferredPanId)
{
    auto* slice = preferredMemorySlice(preferredPanId);
    if (!slice) {
        statusBar()->showMessage(
            preferredPanId.isEmpty()
                ? "Open a slice before recalling a memory."
                : "Open a slice on this pan before recalling a memory.",
            3000);
        return false;
    }
    if (slice->isLocked()) {
        slice->notifyTuneBlockedByLock();
        statusBar()->showMessage("Unlock the target slice before recalling a memory.", 3000);
        return false;
    }

    const auto it = m_radioModel.memories().constFind(memoryIndex);
    if (it == m_radioModel.memories().constEnd())
        return false;

    const int sliceId = slice->sliceId();
    if (!activeSlice() || activeSlice()->sliceId() != sliceId)
        setActiveSlice(sliceId);

    slice = m_radioModel.slice(sliceId);
    if (!slice)
        return false;

    const double memoryFreqMhz = it->freq;
    const bool hasMemoryFrequency = memoryFreqMhz > 0.0;
    const QString slicePanId = slice->panId();

    if (hasMemoryFrequency) {
        const QString memoryBand = BandSettings::bandForFrequency(memoryFreqMhz);
        const QString currentBand = BandSettings::bandForFrequency(slice->frequency());
        if (memoryBand != currentBand) {
            const auto xvtrs = xvtrPolicyBandsFrom(m_radioModel.xvtrList());
            const auto stackKeyResult =
                XvtrPolicy::resolveBandStackKey(memoryBand, xvtrs, m_radioModel.capabilities());
            if (stackKeyResult.isSupported()) {
                qCDebug(lcProtocol).noquote().nospace()
                    << "MainWindow: memory recall preselecting band stack memory="
                    << memoryIndex
                    << " pan=" << slicePanId
                    << " from_band=" << currentBand
                    << " to_band=" << memoryBand
                    << " key=" << stackKeyResult.key;
                emit bandStackRestoreStarting(slicePanId);
                m_bandSettings.setCurrentBand(memoryBand);
                // #4142: during the profile-load hold a bare sendCommand()
                // band= write is silently destroyed and the recall lands on
                // the wrong band stack. requestPanBand defers it instead; the
                // dispatch signal starts the reconstruction guard at replay.
                m_radioModel.requestPanBand(slicePanId, stackKeyResult.key);
                QTimer::singleShot(300, this, [this, slicePanId]() {
                    reassertUnmutedSliceAudioForPan(slicePanId);
                });
            } else {
                qCWarning(lcProtocol).noquote().nospace()
                    << "MainWindow: memory recall cannot preselect band stack memory="
                    << memoryIndex
                    << " band=" << memoryBand
                    << " reason=" << stackKeyResult.unsupportedReason
                    << " available_xvtrs=" << xvtrListSummary(xvtrs);
            }
        }
    }

    m_pendingMemoryRevealSliceId = sliceId;
    m_pendingMemoryRevealTargetMhz = hasMemoryFrequency ? memoryFreqMhz : 0.0;
    if (m_radioModel.recallMemory(memoryIndex, sliceId) == ReceiveDispatch::Unsupported) {
        m_pendingMemoryRevealSliceId = -1;
        m_pendingMemoryRevealTargetMhz = 0.0;
        return false;
    }
    // ANAN fork, build 452: the rest of the memory's snapshot (volume, NB / NR,
    // AGC, antennas, LNA, attenuator, view ...) after its own frequency, mode
    // and filter have been set by the recall above (no step, build 453).
    if (!m_radioModel.usesFlexCommandPlane()) {
        const QString snap = m_radioModel.memories().value(memoryIndex).recallJson;
        if (!snap.isEmpty()) {
            QTimer::singleShot(60, this, [this, sliceId, snap] {
                if (SliceModel* s = m_radioModel.slice(sliceId))
                    applyRecallSnapshot(s, RecallSnapshot::fromText(snap), false);
            });
        }
    }
    QTimer::singleShot(750, this, [this, sliceId]() {
        if (m_pendingMemoryRevealSliceId != sliceId)
            return;
        const double targetMhz = m_pendingMemoryRevealTargetMhz;
        m_pendingMemoryRevealSliceId = -1;
        m_pendingMemoryRevealTargetMhz = 0.0;
        if (auto* pendingSlice = m_radioModel.slice(sliceId)) {
            const double revealMhz = targetMhz > 0.0 ? targetMhz : pendingSlice->frequency();
            const TuneCenteringResult result =
                revealFrequencyIfNeeded(pendingSlice, revealMhz,
                                        TuneIntent::CommandedTargetCenter,
                                        "memory-apply-timeout");
            logTunePolicyDecision("memory-apply-timeout", TuneIntent::CommandedTargetCenter,
                                  pendingSlice->frequency(), revealMhz,
                                  result);
        }
    });

    return true;
}

// QSO-recorder notices. Non-blocking, because producers include the bridge's
// reply path and QsoRecorder::onMoxChanged (QMessageBox::warning() would spin a
// nested loop mid-transmission). Deduped by key, since auto-record and the
// zero-capture diagnostic can fire every over.
void MainWindow::showRecorderNotice(const QString& key,
                                    const QString& title,
                                    const QString& text)
{
    if (m_recorderNotice) {
        if (m_recorderNoticeKey == key) {
            // Same cause still unacknowledged — surface the existing box rather
            // than adding another saying the same thing.
            m_recorderNotice->raise();
            m_recorderNotice->activateWindow();
            return;
        }
        // A different problem supersedes the old message.
        m_recorderNotice->close();
    }

    auto* box = new QMessageBox(QMessageBox::Warning, title, text,
                                QMessageBox::Ok, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    m_recorderNotice = box;
    m_recorderNoticeKey = key;
    box->open();   // NOT exec(): returns immediately, no nested event loop
}

// The title-bar speaker and master slider show the path the operator hears:
// the PC sink with PC Audio on, the radio's line out with it off.
void MainWindow::syncTitleBarOutput()
{
    if (!m_titleBar || !m_audio)
        return;
    const bool pcAudio = AppSettings::instance().value("PcAudioEnabled", "True").toString() == "True";
    if (pcAudio) {
        m_titleBar->setLineoutMuted(m_audio->isMuted());
        m_titleBar->setMasterVolume(qRound(m_audio->rxVolume() * 100.0f));
    } else {
        m_titleBar->setLineoutMuted(m_radioModel.lineoutMute());
        m_titleBar->setMasterVolume(m_radioModel.lineoutGain());
    }
}

void MainWindow::applyMasterVolume(int pct)
{
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    bool pcAudio = AppSettings::instance().value("PcAudioEnabled", "True").toString() == "True";
    if (pcAudio)
        m_audio->setRxVolume(pct / 100.0f);
    else
        m_radioModel.setLineoutGain(pct);
    // MasterVolume is the PC sink's level only. With PC Audio off this moves
    // the radio's output, which RadioModel reads back from lineoutGain().
    if (pcAudio) {
        auto& s = AppSettings::instance();
        s.setValue(QStringLiteral("MasterVolume"), QString::number(pct));
        s.save();
    }
#ifdef HAVE_WEBSOCKETS
    if (tciServer()) tciServer()->broadcastMasterVolume(pct);
#endif
}

// onSliceAdded() / onSliceRemoved() lives in MainWindow_Wiring.cpp (#3351 Phase 1d).
QString MainWindow::rfGainSettingsKey(SpectrumWidget* sw) const
{
    if (!sw)
        return QStringLiteral("DisplayRfGain");
    const QString base = sw->settingsKey(QStringLiteral("DisplayRfGain"));
    const QString family = m_radioModel.backendCapabilities().family;
    if (family.isEmpty() || family == QLatin1String("flex"))
        return base;                       // unchanged for Flex and when unknown
    return base + QLatin1Char('_') + family;
}

// Family-scoped ALWAYS, with no Flex exception. rfGainSettingsKey() leaves Flex
// un-suffixed because its key predates the scoping and had to stay readable by
// an older build; this one is new, so there is no history to preserve and no
// reason to let two families share a switch that only one of them has.
void MainWindow::applyTuningRangeToOverlayMenu(SpectrumOverlayMenu* menu) const
{
    if (!menu)
        return;
    const RadioCapabilities caps = m_radioModel.backendCapabilities();
    // Zero/zero when the backend reports no range, which the menu reads as
    // "unconstrained" — so a Flex, and a disconnected session, both keep every
    // band button live exactly as before.
    menu->setTuningRangeMhz(caps.tuningMinHz / 1.0e6, caps.tuningMaxHz / 1.0e6);
}

void MainWindow::applyNotchCapabilities(SpectrumWidget* sw) const
{
    if (!sw)
        return;
    const RadioCapabilities caps = m_radioModel.backendCapabilities();
    // A DISCONNECTED session keeps the controls rather than having them appear
    // on connect — same reasoning as applyTuningRangeToOverlayMenu, which reads
    // an unreported range as unconstrained. maxNotchFilters defaults to 0, and
    // 0 means "cannot notch", so without this a disconnected app would hide the
    // +TNF button it has always shown.
    const bool connected = m_radioModel.isConnected();
    const int maxNotches = connected ? caps.maxNotchFilters : 1000;
    const bool hasDepth = connected ? caps.notchHasDepth : true;
    // Guard against a backend that declares a ceiling but no width bounds.
    const int minWidth = (connected && caps.notchMinWidthHz > 0.0)
                             ? static_cast<int>(caps.notchMinWidthHz + 0.5) : 10;
    const int maxWidth = (connected && caps.notchMaxWidthHz > 0.0)
                             ? static_cast<int>(caps.notchMaxWidthHz + 0.5) : 12000;

    sw->setNotchCapabilities(maxNotches, hasDepth, minWidth, maxWidth);
}

// Repaint the make / model / version stack from whatever is currently known.
//
// One owner for all three labels, because their inputs arrive on different
// signals: the model and version come with infoChanged, the manufacturer with
// capabilitiesChanged, and either can land first. Each label hides when it has
// nothing to say — see the stack's construction for why the third row must
// never be visible at the same time as the other two.
void MainWindow::refreshRadioIdentityLabels()
{
    if (!m_radioInfoLabel || !m_radioVersionLabel || !m_radioMakeLabel) {
        return;
    }

    const QString model = m_radioInfoLabel->text();
    const bool showMake = !m_radioManufacturer.isEmpty()
                          && !model.isEmpty()
                          && !modelStringCarriesManufacturer(model, m_radioManufacturer);
    m_radioMakeLabel->setText(showMake ? m_radioManufacturer : QString());
    m_radioMakeLabel->setVisible(showMake);
    m_radioInfoLabel->setVisible(!model.isEmpty());
    m_radioVersionLabel->setVisible(!m_radioVersionLabel->text().isEmpty());
    applyFirmwareCurrencyToVersionLabel();
    updateStatusBarMinimumWidth();
}

void MainWindow::applyCapabilitiesToUi(bool live, const RadioCapabilities& liveCaps)
{
    // See the header for why every flag is `!connected || caps.x` and why each
    // surface gets exactly one owning call.
    // ANAN fork build 302 (operator, 11.11: before the radio connects the
    // screen showed Flex's buttons and elements). This fork drives openHPSDR
    // radios only, so while nothing is connected the gates below read what an
    // openHPSDR backend declares before it connects (RadioModel::
    // uiCapabilities), as if connected; `live` is kept for what is a fact of a
    // real session (the manufacturer, the mic meter, the last readings).
    const RadioCapabilities caps = live ? liveCaps : m_radioModel.uiCapabilities();
    const bool connected = true;

    // Manufacturer clears on disconnect (no permissive `!connected ||`): it is a
    // fact about a connected radio, a text value rather than a control.
    m_radioManufacturer = live ? caps.manufacturer : QString();
    refreshRadioIdentityLabels();

    // The compact status stack gives PA temperature priority whenever the
    // active backend declares it. Flex also publishes a PACURRENT meter, but
    // that reading clips and must not replace its authoritative PATEMP value.
    // Radios without temperature retain the established Vd/Id presentation
    // when their calibrated meter definitions arrive.
    m_paCurrentStatusPreferred = connected && !caps.hasPaTemperatureTelemetry;
    updatePaTempLabel();

    // ── Mic sources: MIC / BAL / LINE / ACC are Flex connectors ────────────
    // A radio that cannot have its input chosen by a client collapses to PC.
    if (m_appletPanel) {
        // Absent (or disconnected): the default record, PROC 0..2.
        const RadioCapabilities::SpeechProcessorControl proc =
            (connected ? caps.speechProcessorControl : std::nullopt)
                .value_or(RadioCapabilities::SpeechProcessorControl{});
        m_appletPanel->phoneCwApplet()->setSpeechProcessorPresentation(
            proc.label, proc.levelMaximum);
        m_appletPanel->setSelectableMicInputs(!connected || caps.hasSelectableMicInputs);
        // The mic-level gauge follows the METER, not the capability: a Flex
        // does not let a client pick its input either and still publishes
        // MICPEAK. Absence of the meter is the only thing that means the face
        // can never move.
        // Empty on disconnect, which RESTORES the operator's own list rather
        // than stranding them on the last radio's three filters.
        m_appletPanel->setRadioFilterControl(
            connected ? caps.rxFilterControl : RxFilterControl{});
        m_appletPanel->setRadioFilterWidths(connected ? caps.rxFilterWidthsHz
                                                      : QList<int>{});
        // Same contract for the TRANSMIT passband, and the same restore-on-
        // disconnect: an Icom's four-to-six discrete low cuts must not outlive
        // the session and leave a Flex's continuous control stepping through
        // another radio's list.
        m_appletPanel->setMicLevelMeterState(
            live ? MicMeterSessionState::Connected
                      : MicMeterSessionState::Disconnected,
            m_radioModel.meterModel().hasMicPeakMeter());
    }

    // Two independent properties whose OR is the auto-floor gate
    // (noiseFloorAutoAdjustAllowed): the radio owns the dBm scale (fixed-cal
    // CI-V scopes have no range command), or bins are computed on this host
    // (HL2, ANAN, RTL-SDR). `!connected ||` resets the echo default so an Icom
    // setting cannot leak; panBinsAbsolute() defaults false via `connected &&`.
    {
        const bool radioOwnsScale = !connected || caps.radioOwnsDbmScale;
        const bool binsAbsolute = connected && caps.panBinsAbsolute();
        const QList<SpectrumWidget*> spectra = findChildren<SpectrumWidget*>();
        for (SpectrumWidget* spectrum : spectra) {
            spectrum->setRadioOwnsDbmScale(radioOwnsScale);
            spectrum->setPanBinsAbsolute(binsAbsolute);
        }
    }
    syncSquelchScaleToUi();
    syncActiveSliceSquelchLineToSpectrums();
    syncActiveSliceAutoSquelchToSpectrums();

    // ── Profiles: the PROF applet, the Profiles menu, and both dialogs ──────
    const bool profiles = !connected || caps.hasProfiles;
    if (m_appletPanel) {
        m_appletPanel->setProfilesVisible(profiles);
    }
    if (m_profilesMenu) {
        // Hide the whole menu, not just its two dialog entries: the rest of it
        // is the radio's global-profile list, which on a radio without profiles
        // is permanently empty. A "Profiles" menu containing nothing but two
        // dialogs that can only report emptiness is worse than no menu.
        m_profilesMenu->menuAction()->setVisible(profiles);
    }
    // Close a dialog already open when the capability goes away — leaving the
    // Profile Manager on screen listing a store the connected radio does not
    // have is the same lie the menu entry would be.
    if (!profiles) {
        if (m_profileManagerDialog) {
            m_profileManagerDialog->close();
        }
        if (m_profileImportExportDialog) {
            m_profileImportExportDialog->close();
        }
    }

    // ── DAX: the DAX and DAX-IQ applets, and the autostart toggle ──────────
    //
    const bool dax = !connected || caps.hasDaxStreams;
    bool nativeDax = false;
#if defined(HAVE_WEBSOCKETS) && (defined(Q_OS_MACOS) || defined(HAVE_PIPEWIRE))
    nativeDax = connected && caps.receiveAudioExport.has_value();
#endif
    if (m_appletPanel) {
        m_appletPanel->setDaxStreamsVisible(dax,nativeDax);
        m_appletPanel->daxApplet()->setNativeReceiveRouting(nativeDax);
    }
    for (VfoWidget* vfo : findChildren<VfoWidget*>()) {
        vfo->setDaxVisible(dax);
    }

    // Extended DSP (NRS / RNN / NRF): read via hasExtendedDspFilters(), which
    // answers from the model-name table while disconnected; caps would force
    // false on the disconnect edge. Covers a capability revision while VFOs
    // exist; slice-creation and infoChanged pushes cover new VFOs.
    const bool extendedDsp = m_radioModel.hasExtendedDspFilters();

    // ── Radio-side DSP: NR / NB / ANF / NRL / ANFL / ANFT in every slice VFO ──
    //
    // Both accessors apply their own permissive rule for the disconnected case,
    // which is why neither reads off `caps` here.
    const bool radioSideDsp = m_radioModel.hasRadioSideDsp();
    // The two NARROWER claims under it, read straight off `caps`.
    //
    // No permissive-on-disconnect rule for either, and they differ on which way
    // that falls. hasLmsNoiseFilters follows radioSideDsp's own accessor
    // upstream — with no radio attached radioSideDsp is already permissive, so
    // taking caps here would hide NRL/ANFL/ANFT on the disconnect edge of a
    // Flex session; it therefore only narrows while CONNECTED. hasManualNotch
    // is the reverse: MN is a new button that must not appear on a radio that
    // has not claimed it, disconnected included.
    const bool lmsNoiseFilters = !connected || caps.hasLmsNoiseFilters;
    const bool manualNotch = connected && caps.hasManualNotch;
    // Same non-permissive rule as manualNotch, and for the mirror of its
    // reason: this one can only ADD the NB button, so a permissive read would
    // put NB on screen for radios that claim neither capability.
    const bool hostNoiseBlanker = connected && caps.hasHostNoiseBlanker;

    if (m_panStack) {
        for (auto* applet : m_panStack->allApplets()) {
            auto* sw = applet->spectrumWidget();
            if (!sw) {
                continue;
            }
            for (auto* vfo : sw->findChildren<VfoWidget*>()) {
                vfo->setHasExtendedDsp(extendedDsp);
                vfo->setHasRadioSideDsp(radioSideDsp);
                vfo->setHasLmsNoiseFilters(lmsNoiseFilters);
                vfo->setHasManualNotch(manualNotch);
                vfo->setHasHostNoiseBlanker(hostNoiseBlanker);
                // The VFO's filter grid and the RX applet's are two views of one
                // radio; only the applet was being told what the hardware has.
                vfo->setRadioFilterControl(
                    connected ? caps.rxFilterControl : RxFilterControl{});
                vfo->setRadioFilterWidths(connected ? caps.rxFilterWidthsHz
                                                    : QList<int>{});
            }
            // WNB lives in the pan's overlay menu, not the VFO.
            applyRadioSideDspToPanDisplay(sw);
            // Notch controls follow the same rule: they belong to the pan, and
            // whether the radio can back them is a capability. This is the
            // connect-time push — the per-pan sites cover panadapters created
            // afterwards.
            applyNotchCapabilities(sw);
        }
    }

    // ── APD: one owning method in TxApplet ANDs this with apdConfigurable ────
    //
    // NOT a replacement for apdConfigurable, which stays the authority on
    // whether a Flex reports the predistorter as configurable. This is the
    // second input: apdConfigurable only ever arrives from Flex status, so on a
    // backend that never sends it the row's state would otherwise depend on
    // session history rather than on the connected radio.
    if (m_appletPanel && m_appletPanel->txApplet()) {
        m_appletPanel->txApplet()->setRadioSideDspAvailable(radioSideDsp);
    }

    // ── APF on the P/CW pane's CW face (#4879) ──────────────────────────────
    //
    // NOT hasRadioSideDsp: Icom declares that true for NR/NB/notch and has no
    // APF register. The row's only effect is Flex `slice set <n> apf=`, so it
    // rides hasAudioPeakingFilter (permissive while disconnected, like LMS).
    // The DSP-tab APF button is still ungated — pre-existing, left alone.
    if (m_appletPanel && m_appletPanel->phoneCwApplet()) {
        const RadioCapabilities cwCaps = connected ? caps : RadioCapabilities{};
        m_appletPanel->phoneCwApplet()->setCompressionMaximumDb(cwCaps.compressionMaximumDb);
        m_appletPanel->phoneCwApplet()->setAlcMeterUnit(cwCaps.alcMeterUnit);
        m_appletPanel->phoneCwApplet()->setCwControlLimits(
            cwCaps.cwSpeedMinWpm, cwCaps.cwSpeedMaxWpm,
            cwCaps.cwPitchMinHz, cwCaps.cwPitchMaxHz, cwCaps.cwPitchStepHz);
        m_appletPanel->phoneCwApplet()->setHasAudioPeakingFilter(
            m_radioModel.hasAudioPeakingFilter());
        // The ALC Gain gauge, on the meter EXISTING rather than on a
        // capability flag: only the HL2 publishes TX:ALCGAIN, and the Phone
        // panel is shared. `connected &&` rather than the permissive
        // `!connected ||` used above — a disconnected panel must be the panel
        // that shipped before this gauge, and the disconnect edge is what
        // takes the row back down after an HL2 session so the next Flex
        // connect does not inherit it.
        m_appletPanel->phoneCwApplet()->setHasAlcGainMeter(
            connected && m_radioModel.meterModel().hasAlcGainMeter());
    }

    // The 8-band graphic EQ is shown on every family: ClientEq implements it
    // via wireHostModulatedVoiceChain() for backends without a Flex command
    // plane, and applyGraphicEqToClientEq() excludes Flex so only one applies.
    if (m_appletPanel) {
        m_appletPanel->setHardwareEqVisible(true);
    }

    // ── The status bar's PA stack: temperature on top, supply rail below ───
    //
    // BOTH rows are now gated, each on its own evidence, and the stack itself
    // comes down when neither survives.
    //
    // The volts row is suppressed on hasSupplyVoltageTelemetry because it is fed
    // from the Flex-named "+13.8A" meter and MeterModel emits
    // hwTelemetryChanged whenever EITHER half changes — so on a radio that
    // reports only PA temperature the volts half arrives as its 0.0f
    // initialiser on every tick.
    //
    // The temperature row was previously left alone on the grounds that hiding
    // the stack would delete the HL2's genuine reading to suppress a broken
    // sibling. That reasoning held against hiding the STACK; it does not apply
    // to a per-radio gate, which is what this is. The row is withdrawn only
    // when the radio's own capability record says the protocol HAS no
    // temperature field — a claim about the wire format, not about a value that
    // has yet to arrive — and only when no PA-current reading is available to
    // occupy the same row. Radios that report a temperature, or that have made
    // no such claim, are untouched by construction.
    // A readout the radio can never produce, as distinct from one that has not
    // arrived yet. The two capability flags are re-checked so a real reading
    // always wins over the audit if a backend ever declared both.
    const bool paTemperatureWithdrawn =
        connected
        && caps.paTelemetryAudit.has_value()
        && caps.paTelemetryAudit->temperatureAbsent
        && !caps.hasPaTemperatureTelemetry
        && !caps.hasPaCurrentTelemetry;
    if (m_paTempLabel) {
        m_paTempLabel->setVisible(!paTemperatureWithdrawn);
    }
    if (m_supplyVoltLabel) {
        m_supplyVoltLabel->setVisible(!connected || caps.hasSupplyVoltageTelemetry);
        if (!live) {
            // Drop the previous session's readings instead of leaving them on
            // screen with no radio attached — the same "do not assert what the
            // radio did not report" rule this gate exists for. MeterModel::clear()
            // resets the underlying sentinels, but no further hwTelemetryChanged
            // arrives after a disconnect to repaint either label, so the text has
            // to be dropped here or a Flex's last rail voltage survives its own
            // disconnect. Each row reuses its own established no-value rendering:
            // a bare dash for the rail, "PA --" for the temperature.
            m_supplyVoltLabel->setText(QStringLiteral("—"));
            m_hasPaTempTelemetry = false;
            updatePaTempLabel();
        }
    }
    // Both rows withdrawn: take the container down too, and the separator after
    // it. Its minimum width is PINNED by reserveTelemetryStack(), so hiding only
    // the children would leave a reserved, empty gap sitting between two
    // separators.
    if (m_paStack) {
        const bool anyPaRow =
            (m_paTempLabel && m_paTempLabel->isVisibleTo(m_paStack))
            || (m_supplyVoltLabel && m_supplyVoltLabel->isVisibleTo(m_paStack));
        m_paStack->setVisible(anyPaRow);
        if (m_paSeparator) {
            m_paSeparator->setVisible(anyPaRow);
        }
    }
    // After the hide, not before: hiding the stack drops its pinned minimum out
    // of m_statusBarContainer->minimumSizeHint(), which this only ever READS.
    // Hiding one row alone changes nothing, since the pin holds the width.
    updateStatusBarMinimumWidth();

    // CWX/CWK, DVK and FDX status-bar toggles are HIDDEN without the capability:
    // each is a firmware verb (`cwx`, `dvk`, `radio set full_duplex_enabled=`)
    // with nothing behind it otherwise. Not gated: ASR (host-side, every
    // family) and TNF (a host-side notch is landing; see RadioCapabilities.h).
    // The CWX/DVK panels hide with their buttons, since they survive a
    // reconnect.
    const bool cwx = !connected || caps.hasRadioSideCwKeyer;
    // The keyer surface serves the radio DVK and the client-side keyer, so it
    // survives a radio that has no DVK of its own as long as it can transmit.
    const bool dvk = !connected || caps.hasVoiceKeyer || caps.canTransmit;
    const bool fdx = !connected || caps.hasFullDuplex;

    const QString cwKeyerName = connected ? caps.cwTextKeyerName
                                          : QStringLiteral("CWX");
    if (m_cwxIndicator) {
        // CWX is FlexRadio's name. Icom exposes the same shared panel through
        // its CI-V text keyer, so call that surface CWK rather than implying
        // that the radio implements Flex's CWX protocol.
        m_cwxIndicator->setText(cwKeyerName);
        m_cwxIndicator->setVisible(cwx);
    }
    if (m_cwxPanel) {
        m_cwxPanel->configureTextKeyer(
            cwKeyerName,
            connected ? caps.cwTextMinWpm : 5,
            connected ? caps.cwTextMaxWpm : 100,
            !connected || caps.cwTextSupportsLive,
            !connected || caps.cwTextHasStoredMacros);
    }
    if (!cwx && m_cwxPanel) {
        m_cwxPanel->hide();
    }
    if (m_dvkIndicator) {
        m_dvkIndicator->setVisible(dvk);
    }
    if (!dvk && m_dvkPanel) {
        m_dvkPanel->hide();
    }
    if (m_fdxIndicator) {
        m_fdxIndicator->setVisible(fdx);
    }
    // updateKeyerAvailability() owns the enabled/dim state and the F1-F12 arming
    // for the two keyers, and applies the same capabilities. Run it here so a
    // mid-session revision disarms the shortcuts at the moment the buttons go,
    // rather than waiting for the next TX-slice mode change.
    updateKeyerAvailability();

    // ── Flex platform features that are not DSP ─────────────────────────────
    if (m_waveformsAction) {
        m_waveformsAction->setVisible(!connected || caps.hasWaveforms);
    }
    if (m_ax25HfPacketDecodeDialog) {
        m_ax25HfPacketDecodeDialog->setDstarTabAvailable(
            connected, caps.hasWaveforms);
    }
    if (m_multiFlexAction) {
        m_multiFlexAction->setVisible(!connected || caps.hasMultiClientSessions);
    }
    // The dashboard stays open beside the main window, so a radio without
    // multi-client sessions closes it rather than leaving it to drive one.
    if (connected && !caps.hasMultiClientSessions && m_multiFlexDialog) {
        m_multiFlexDialog->close();  // QPointer, guarded above
    }
    updateToolsMenuState();
    // Both entries open the SAME host serial knob (m_aetherControlAction is
    // this app's name for it), so neither is a radio capability -- see #5778.
    // Connecting to a non-Flex radio must also leave its window open.
    if (m_aetherControlAction) {
        m_aetherControlAction->setVisible(true);
    }
    if (m_flexControlKnobAction) {
        m_flexControlKnobAction->setVisible(true);
    }

    // TX Band Settings and Inhibit-during-TUNE drive Flex interlock/band
    // verbs that a backend with no command plane drops. Doctrine (#5263):
    // dim, never hide — the entries stay visible on every family, disabled
    // with a reason where the backend cannot honor them. Permissive on
    // disconnect like every gate in this function.
    {
        const bool cmdPlane = !connected || m_radioModel.hasCommandPlane();
        const QString why =
            cmdPlane ? QString() : tr("Not supported by this radio");
        // The reason rides on the tooltip AND on an accessible channel. A
        // tooltip is a mouse affordance that a screen reader never sees, so
        // setEnabled + setToolTip alone leaves a blind operator with a dead
        // menu entry and no stated cause — short of M0 item 3's own acceptance
        // from the day it merged (#5262 M3a, #4896).
        //
        // QAction has no accessibleDescription; Qt exposes an action's status
        // tip to accessibility clients, so that is where the reason goes.
        if (m_txBandAction) {
            m_txBandAction->setEnabled(cmdPlane);
            m_txBandAction->setToolTip(why);
            m_txBandAction->setStatusTip(why);
        }
        if (m_tuneInhibitMenu) {
            m_tuneInhibitMenu->menuAction()->setEnabled(cmdPlane);
            m_tuneInhibitMenu->menuAction()->setToolTip(why);
            m_tuneInhibitMenu->menuAction()->setStatusTip(why);
        }
    }

    // GPS readout and dialog need the family capability AND confirmed unit
    // hardware (optional-GPSDO 6000-series); a control that can only wait reads
    // as a missing fix. The stack also holds the 10 MHz reference readout and
    // hides with its trailing separator. The dialog is closed, not left
    // reporting "Waiting for a valid GPS fix".
    const bool gps = !connected
        || (caps.hasGpsLocation && m_radioModel.hasGpsHardware());
    if (m_gpsStatusButton) {
        m_gpsStatusButton->setVisible(gps);
    }
    if (m_gpsSeparator) {
        m_gpsSeparator->setVisible(gps);
    }
    if (!gps && m_gpsLocationDialog) {
        m_gpsLocationDialog->close();  // QPointer — guarded above
    }
    // Recompute the status bar floor (these widgets are ~90 px of it). On
    // connect/disconnect onConnectionStateChanged() also recomputes, but a
    // mid-session capabilitiesChanged has nothing else behind it.
    updateStatusBarMinimumWidth();

}

// Takes the WIDGET, not just its menu, because the waterfall auto-black gate has
// to reach both and they must never disagree about whether HW exists — the menu
// decides what the button shows, the widget decides what actually renders.
void MainWindow::applyRadioSideDspToPanDisplay(SpectrumWidget* sw) const
{
    if (!sw) {
        return;
    }
    sw->setPanGeometryConfirmationRequired(m_radioModel.confirmsReceiveControls());
    auto* menu = sw->overlayMenu();
    if (menu) {
        menu->setRadioSideDspAvailable(m_radioModel.hasRadioSideDsp());
        // The Black Level button's HW position, which is a radio-side display
        // computation rather than radio-side audio DSP — so it needs its own
        // capability, not a ride on hasRadioSideDsp. (#4606)
        menu->setRadioSideAutoBlackAvailable(
            m_radioModel.hasRadioSideWaterfallAutoBlack());
        // The per-pan DAX button and panel, which the capability gate previously
        // missed — so an HL2 kept IQ Ch / DAX Ch selectors that reach nothing.
        menu->setDaxStreamsAvailable(m_radioModel.hasDaxStreams());
        // ANAN fork build 1239: the +TNF button by View > Appearance > Title
        // Bar > Show TNF Button (on by default).
        menu->setTnfButtonShown(AppSettings::instance()
                                    .value(QStringLiteral("ShowTnfButton"), QStringLiteral("True"))
                                    .toString() == QStringLiteral("True"));
        // The Auto checkbox beside RF Gain. Non-permissive when disconnected,
        // so it appears only once a backend has actually claimed the loop.
        //
        // AVAILABILITY AND ARMED STATE TOGETHER, on this one existing fanout.
        // The switch is persisted by the BACKEND in its own operating state
        // (docs/HERMES.md: never a flat AppSettings key), so it can already be
        // armed by the time this runs on a reconnect -- and a checkbox that
        // did not reflect that would report a control as off while it was
        // holding the operator's gain down.
        auto* autoGain = m_radioModel.autoRfGain();
        const bool armed = autoGain && autoGain->isArmed();
        menu->setAutoRfGainAvailable(autoGain != nullptr);
        menu->setAutoRfGainEnabled(armed);
        // AND IF THE LAST REQUEST WAS REFUSED BEFORE THIS PAN EXISTED. The
        // backend's connect-time restore settles inside its link-up handler,
        // after it has emitted connected() and before the pans that would have
        // heard autoRfGainArmSettled are built. The reason is still on the
        // control, and the description is the only channel a late pan has for
        // it. No card: nothing just happened, this pan is only catching up.
        if (autoGain && !armed) {
            menu->setAutoRfGainRefusalDescription(autoGain->lastArmRefusalReason());
        }
    }
    // A MASK, not a rewrite: the operator's stored HW preference survives a
    // session on a radio that has no hardware black level, and comes back by
    // itself on the next Flex. Does not write AppSettings.
    sw->setRadioSideAutoBlackAvailable(
        m_radioModel.hasRadioSideWaterfallAutoBlack());
    // No RadioModel push here: this runs per pan, but
    // setWaterfallAutoBlackSource() is global (applies to activeWfId()), so the
    // last pan would win and each infoChanged would send `display panafall set
    // … auto_black=` per pan. The model is pushed once per connect in
    // wirePanLifecycle and on operator click (#4606).
}

SliceModel* MainWindow::activeSlice() const
{
    SliceModel* cached = nullptr;
    if (m_activeSliceId >= 0) {
        cached = m_radioModel.slice(m_activeSliceId);
        if (cached && cached->isActive()) {
            return cached;
        }
    }
    for (SliceModel* slice : m_radioModel.slices()) {
        if (slice && slice->isActive()) {
            return slice;
        }
    }
    if (cached) {
        return cached;
    }
    return nullptr;
}

void MainWindow::pushRxFilterCutoffsToEq()
{
    int audioLow = 0;
    int audioHigh = 0;
    if (auto* s = activeSlice()) {
        const int lo = s->filterLow();
        const int hi = s->filterHigh();
        const int absLo = std::abs(lo);
        const int absHi = std::abs(hi);
        // Same sign (or one zero): one-sided passband — audio range
        // is [min(|lo|, |hi|), max(|lo|, |hi|)].  This covers SSB
        // (one of lo/hi is 0) and CW (lo/hi both same sign around pitch).
        // Opposite signs: symmetric around carrier (AM/FM/SAM) — audio
        // baseband starts at 0 and runs to max(|lo|, |hi|).
        const bool sameSign = (lo >= 0 && hi >= 0) || (lo <= 0 && hi <= 0);
        audioLow  = sameSign ? std::min(absLo, absHi) : 0;
        audioHigh = std::max(absLo, absHi);
    }
    if (m_appletPanel && m_appletPanel->clientEqRxApplet())
        m_appletPanel->clientEqRxApplet()->setRxFilterCutoffs(audioLow, audioHigh);
    if (m_clientEqEditor)
        m_clientEqEditor->setRxFilterCutoffs(audioLow, audioHigh);

    // AetherRX's own EQ page draws the same edges, and carries the width row
    // beneath its toolbar -- so it gets the ladder for the mode as well.
    if (m_rxDialog && m_rxDialog->eqPanel()) {
        StripEqPanel* eq = m_rxDialog->eqPanel();
        eq->setRxFilterCutoffs(audioLow, audioHigh);
        if (auto* s = activeSlice()) {
            eq->setRxFilterPresets(
                ModeFilters::widthsForMode(s->mode()),
                ModeFilters::widthForEdges(s->mode(), s->filterLow(),
                                           s->filterHigh()));
        } else {
            eq->setRxFilterPresets({}, 0);
        }
    }
}

const char* MainWindow::tuneIntentName(TuneIntent intent)
{
    switch (intent) {
    case TuneIntent::IncrementalTune: return "IncrementalTune";
    case TuneIntent::AbsoluteJump:    return "AbsoluteJump";
    case TuneIntent::CommandedTargetCenter: return "CommandedTargetCenter";
    case TuneIntent::ExplicitPan:     return "ExplicitPan";
    case TuneIntent::RevealOffscreen: return "RevealOffscreen";
    }
    return "Unknown";
}

bool MainWindow::panFollowEnabled() const
{
    // ANAN fork build 845 (operator, 27.11: "remove the item; our new
    // settings cover that behaviour too"). On the ANAN / Hermes-Lite 2 the
    // radio's driver moves the panadapter itself (Jump From Edge, build 844;
    // 0 % = following), so the interface's own following stays off -- it
    // went first (on the flag's edge) and the jump rarely got its turn. Other
    // radios keep the stored value (no menu item any more; default on).
    if (m_radioModel.isAnanRadio())
        return false;
    return AppSettings::instance().value("PanFollowVfo", "True").toString() == "True";
}

void MainWindow::logTunePolicyDecision(const char* source, TuneIntent intent,
                                       double oldFreqMhz, double newFreqMhz,
                                       const TuneCenteringResult& result) const
{
    qDebug().nospace()
        << "TunePolicy:"
        << " source=" << source
        << " intent=" << tuneIntentName(intent)
        << " oldFreq=" << oldFreqMhz
        << " newFreq=" << newFreqMhz
        << " oldCenter=" << result.oldCenterMhz
        << " newCenter=" << result.newCenterMhz
        << " bandwidth=" << result.bandwidthMhz
        << " followRevealTriggered=" << result.followRevealTriggered
        << " hardCenterUsed=" << result.hardCenterUsed
        << " animationMs=" << result.animationDurationMs;
}

void MainWindow::pushSliceFrequencyToOverlays(SliceModel* slice, double mhz)
{
    if (!slice) {
        return;
    }

    mhz = centerLockDisplayFrequency(slice, mhz);
    snapCenterLocksForTuningSlice(slice, mhz, true);

    const QString freqStr = vfoFrequencyText(mhz);
    auto pushOne = [this, mhz, &freqStr](SliceModel* s) {
        if (!s) {
            return;
        }
        SpectrumWidget* sw = spectrumForSlice(s);
        if (!sw) {
            return;
        }
        if (VfoWidget* vfo = sw->vfoWidget(s->sliceId())) {
            vfo->freqLabel()->setText(freqStr);
        }
        sw->setSliceOverlay(s->sliceId(), mhz,
            s->filterLow(), s->filterHigh(),
            s->isTxSlice(), s->sliceId() == m_activeSliceId,
            s->mode(), s->rttyMark(), s->rttyShift(),
            s->ritOn(), s->ritFreq(),
            s->xitOn(), s->xitFreq(),
            s->diversity(), s->isDiversityParent(),
            s->isDiversityChild(), s->diversityIndex());
    };

    pushOne(slice);
    if (!slice->diversity()) {
        return;
    }

    for (SliceModel* other : m_radioModel.slices()) {
        if (!isSameDiversityReceivePair(slice, other)) {
            continue;
        }
        pushOne(other);
    }
}

MainWindow::BandStackPreselectResult MainWindow::preselectBandStackForTune(
    SliceModel* slice, double mhz, const char* source)
{
    if (!slice || slice->panId().isEmpty())
        return BandStackPreselectResult::NotNeeded;
    if (mhz <= 54.0 && slice->frequency() <= 54.0)
        return BandStackPreselectResult::NotNeeded;

    const QString targetBand = BandSettings::bandForFrequency(mhz);
    const QString currentBand = BandSettings::bandForFrequency(slice->frequency());
    if (targetBand == currentBand)
        return BandStackPreselectResult::NotNeeded;

    const auto xvtrs = xvtrPolicyBandsFrom(m_radioModel.xvtrList());
    const RadioCapabilities backendCaps = m_radioModel.backendCapabilities();
    const auto admissibility =
        XvtrPolicy::evaluateBandTune(m_radioModel.usesFlexCommandPlane(), targetBand, mhz,
                                     backendCaps.tuningMinHz, backendCaps.tuningMaxHz,
                                     xvtrs, m_radioModel.capabilities());
    if (!admissibility.supported) {
        const QString unsupportedReason =
            bandTuneRefusalText(admissibility, targetBand);
        qCWarning(lcProtocol).noquote().nospace()
            << "MainWindow: direct tune cannot preselect band stack source="
            << (source ? source : "(unknown)")
            << " pan=" << slice->panId()
            << " from_band=" << currentBand
            << " to_band=" << targetBand
            << " freq_mhz=" << QString::number(mhz, 'f', 6)
            << " reason=" << unsupportedReason
            << " available_xvtrs=" << xvtrListSummary(xvtrs);
        statusBar()->showMessage(unsupportedReason, 5000);
        return BandStackPreselectResult::Unsupported;
    }

    // Everything below is Flex band-stack machinery — it ends in
    // `display pan set <pan> band=<key>`, a command plane an Icom or an HL2
    // does not have. The band was admissible, so let the ordinary tune-and-
    // recenter path carry it (#5041).
    if (admissibility.bandStackKey.isEmpty()) {
        // But the band DID change, and the two things that follow from that on
        // a radio with no stack are the same two the band buttons already do
        // (MainWindow_Wiring.cpp). Dropping them here would have let a finished
        // SWR plot from the old band survive a cross-band typed tune and stay
        // on screen describing an antenna the radio is no longer pointed at.
        m_bandSettings.setCurrentBand(targetBand);
        return BandStackPreselectResult::NotNeeded;
    }

    qCDebug(lcProtocol).noquote().nospace()
        << "MainWindow: direct tune preselecting band stack source="
        << (source ? source : "(unknown)")
        << " pan=" << slice->panId()
        << " from_band=" << currentBand
        << " to_band=" << targetBand
        << " key=" << admissibility.bandStackKey;
    emit bandStackRestoreStarting(slice->panId());
    m_bandSettings.setCurrentBand(targetBand);
    // #4142: the cross-band typed tune is the reported bug's worst variant —
    // the `slice tune` half survives the hold while a bare sendCommand()
    // band= write is silently destroyed, so the slice lands outside the pan.
    // requestPanBand defers the band-stack swap and replays it band-first; the
    // dispatch signal starts the reconstruction guard at replay.
    m_radioModel.requestPanBand(slice->panId(), admissibility.bandStackKey);
    QTimer::singleShot(300, this, [this, panId = slice->panId()]() {
        reassertUnmutedSliceAudioForPan(panId);
    });
    return BandStackPreselectResult::Selected;
}

bool MainWindow::tuneBlockedByGuards(SliceModel* slice)
{
    if (!slice)
        return true;
    if (slice->isLocked()) {
        slice->notifyTuneBlockedByLock();
        auto* sw = spectrumForSlice(slice);
        if (slice->sliceId() == m_activeSliceId && sw) {
            m_updatingFromModel = true;
            pushSliceFrequencyToOverlays(slice, slice->frequency());
            m_updatingFromModel = false;
        }
        return true;
    }
    return false;
}

void MainWindow::applyTuneRequest(SliceModel* slice, double mhz,
                                  TuneIntent intent, const char* source)
{
    if (!slice)
        return;
    if (tuneBlockedByGuards(slice))
        return;

    const double oldFreqMhz = slice->frequency();

    // Absolute-target intents (typed VFO entry, spectrum click, spot recall,
    // bandstack recall) must invalidate any in-flight encoder accumulator.
    // The #1524 1 kHz jitter-suppression tolerance otherwise keeps a stale
    // m_flexTargetMhz when the typed frequency lands inside that window,
    // producing the +60 Hz residual reported in #3260.
    if (intent == TuneIntent::CommandedTargetCenter
        || intent == TuneIntent::AbsoluteJump) {
        m_flexTargetMhz = -1.0;
        m_flexCoalesceTimer.stop();
#ifdef HAVE_MIDI
        m_midiTuneTargetMhz = -1.0;
        m_midiTuneIdleTimer.stop();
        m_midiTuneTargetMhzB = -1.0;
        m_midiTuneIdleTimerB.stop();
#endif
    }

    // ANAN fork build 643: under Center Lock a stepping tuner whose next step
    // does not read the slice's (lagging) frequency -- the spectrum wheel
    // (from the drawn filter, which the drag keeps in the middle) and the
    // FlexControl knob (its own target) -- drives the view as a pan drag,
    // as the MIDI knobs do (MainWindow_Controllers.cpp, relativeAction).
    if (intent == TuneIntent::IncrementalTune && source
        && (qstrcmp(source, "spectrum-incremental") == 0 || qstrcmp(source, "flexcontrol") == 0)
        && !m_radioModel.confirmsReceiveControls() && centerLockActiveForSlice(slice)) {
        if (SpectrumWidget* sw = spectrumForSlice(slice)) {
            double viewMhz = mhz;
            if (m_tciIqCenterLockPans.contains(slice->panId()))   // the lock centres the passband
                viewMhz += (slice->filterLow() + slice->filterHigh()) / 2.0e6;
            if (sw->knobPanDragTo(viewMhz))
                return;
        }
    }

    if (m_radioModel.confirmsReceiveControls()) {
        if (m_radioModel.slice(slice->sliceId()) != slice) { return; }
        IRadioBackend::ReceiveTuneView view = IRadioBackend::ReceiveTuneView::Preserve;
        if (intent == TuneIntent::CommandedTargetCenter || centerLockActiveForSlice(slice)) {
            view = IRadioBackend::ReceiveTuneView::Center;
        } else if (intent != TuneIntent::IncrementalTune || panFollowEnabled()) {
            view = IRadioBackend::ReceiveTuneView::Reveal;
        }
        // Receiver and display intent are admitted together. A refusal leaves
        // both observations intact; pending hardware/DSP never moves a flag.
        m_radioModel.requestConfirmedReceiveTune(slice->sliceId(), mhz, view);
        pushSliceFrequencyToOverlays(slice, slice->frequency());
        return;
    }

    holdCenterLockTuneTarget(slice, mhz);
    pushSliceFrequencyToOverlays(slice, mhz);

    const BandStackPreselectResult bandPreselect =
        (intent == TuneIntent::CommandedTargetCenter)
            ? preselectBandStackForTune(slice, mhz, source)
            : BandStackPreselectResult::NotNeeded;
    if (bandPreselect == BandStackPreselectResult::Unsupported) {
        m_centerLockTuneHoldBySlice.remove(slice->sliceId());
        pushSliceFrequencyToOverlays(slice, oldFreqMhz);
        return;
    }

    if (bandPreselect == BandStackPreselectResult::Selected) {
        const int sliceId = slice->sliceId();
        const QString sourceName = QString::fromUtf8(source ? source : "");
        QTimer::singleShot(250, this, [this, sliceId, mhz, sourceName, oldFreqMhz]() {
            auto* pendingSlice = m_radioModel.slice(sliceId);
            if (!pendingSlice || pendingSlice->isLocked())
                return;
            holdCenterLockTuneTarget(pendingSlice, mhz);
            pushSliceFrequencyToOverlays(pendingSlice, mhz);
            pendingSlice->tuneAndRecenter(mhz);

            const QByteArray sourceUtf8 = sourceName.toUtf8();
            const char* delayedSource = sourceUtf8.constData();
            const TuneCenteringResult result =
                revealFrequencyIfNeeded(pendingSlice, mhz,
                                        TuneIntent::CommandedTargetCenter,
                                        delayedSource);
            logTunePolicyDecision(delayedSource, TuneIntent::CommandedTargetCenter,
                                  oldFreqMhz, mhz, result);
        });
        return;
    }

    slice->setFrequency(mhz);

    const TuneCenteringResult result =
        (intent == TuneIntent::IncrementalTune)
            ? panFollowVfo(slice, mhz, source)
            : revealFrequencyIfNeeded(slice, mhz, intent, source);
    logTunePolicyDecision(source, intent, oldFreqMhz, mhz, result);
}

QJsonObject MainWindow::automationTune(double mhz, int sliceId)
{
    // sliceId -1 = active slice (the original verb shape). A named slice is
    // resolved directly so bridge scripts don't need the racy select → tune →
    // restore flap to drive a non-active slice.
    SliceModel* slice = (sliceId >= 0) ? m_radioModel.slice(sliceId)
                                       : activeSlice();
    if (!slice) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            sliceId >= 0
                                ? QStringLiteral("no slice with id %1").arg(sliceId)
                                : QStringLiteral("no slice to tune")}};
    }
    if (sliceId >= 0 && !m_radioModel.sliceMayBelongToUs(sliceId)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("refused: slice %1 belongs to another client").arg(sliceId)}};
    }
    if (slice->isLocked()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("refused: slice %1 is VFO-locked").arg(slice->letter())}};
    }

    applyTuneRequest(slice, mhz, TuneIntent::IncrementalTune, "automation-tune");
    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("tune"), mhz},
                       {QStringLiteral("sliceId"), slice->sliceId()},
                       {QStringLiteral("letter"), slice->letter()}};
}

QJsonObject MainWindow::automationSetCenterLock(int sliceId, bool enabled)
{
    SliceModel* slice = m_radioModel.slice(sliceId);
    if (!slice) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"),
                            QStringLiteral("no slice with id %1").arg(sliceId)}};
    }

    setCenterLockForSlice(slice, enabled);
    return QJsonObject{{QStringLiteral("ok"), true},
                       {QStringLiteral("slice"), QStringLiteral("centerlock")},
                       {QStringLiteral("id"), sliceId},
                       {QStringLiteral("enabled"), enabled}};
}

void MainWindow::applyPanRangeRequest(const QString& panId, double centerMhz,
                                      double bandwidthMhz, const char* source)
{
    if (panId.isEmpty() || bandwidthMhz <= 0.0)
        return;

    centerMhz = std::max(centerMhz, bandwidthMhz / 2.0);

    // ANAN fork build 367: build 366 replaced the centre of every range
    // request under Center Lock with the centre the model held -- but the
    // lock's own follow (the pan moving so the filter stays in the middle)
    // comes through here too, and was pinned to the old centre. Removed: the
    // zoom gestures keep the centre themselves (SpectrumWidget), and the
    // bandwidth of a request is no longer lost (IRadioBackend).

    auto* pan = m_radioModel.panadapter(panId);
    // A fixed span takes the center only, silently: no zoom route can change
    // it, and the dimmed -/+ pair already says why.
    const bool spanFixed = panSpanFixedByBackend();

    if (pan) {
        // Effective (pending-else-model) geometry: during the profile-load
        // hold the model deliberately lags a deferred request; comparing
        // against it would treat the user's pending zoom as "already there"
        // — or re-issue it forever (#4142).
        if (qFuzzyCompare(m_radioModel.effectivePanCenterMhz(panId), centerMhz)
            && (spanFixed
                || qFuzzyCompare(m_radioModel.effectivePanBandwidthMhz(panId),
                                 bandwidthMhz))) {
            return;
        }
    }

    // Center and bandwidth travel together in one command. Explicit zoom
    // workflows are especially sensitive to center/bandwidth skew; splitting
    // them produced the P1/P2 waterfall-loss and zoom-drift bugs.
    //
    // #4142: this pair is classified profile-owned, so it was silently DROPPED
    // during a profile load — zoom and drag, not just typed frequency entry.
    // requestPanCenter() defers and replays it, and only advances the local
    // model when the command actually reaches the wire.
    const bool sent = m_radioModel.requestPanCenter(
        panId, centerMhz, spanFixed ? -1.0 : bandwidthMhz);

    qDebug() << "Pan range request:" << source
             << "center" << centerMhz
             << "bandwidth" << (spanFixed ? QStringLiteral("fixed") : QString::number(bandwidthMhz))
             << (sent ? "" : "(not sent: deferred for profile load or refused)");
}

void MainWindow::setActiveSlice(int sliceId)
{
    setActiveSliceInternal(sliceId, true);
}

void MainWindow::queueActiveSliceForSpectrumTarget(int sliceId)
{
    if (sliceId < 0 || sliceId == m_activeSliceId) {
        m_pendingSpectrumTargetSliceId = -1;
        return;
    }

    m_pendingSpectrumTargetSliceId = sliceId;
    QTimer::singleShot(0, this, [this, sliceId]() {
        if (m_pendingSpectrumTargetSliceId != sliceId)
            return;
        m_pendingSpectrumTargetSliceId = -1;
        if (auto* s = m_radioModel.slice(sliceId))
            setActiveSliceInternal(s->sliceId(), false);
    });
}

void MainWindow::setActiveSliceInternal(int sliceId, bool revealOffscreen)
{
    auto* s = m_radioModel.slice(sliceId);
    if (!s) return;
    // Build 388 (operator, 14.11: "the A and B buttons of the applet let one
    // take the control over"): the receiver the FTX mode has is not made the
    // active one while another receiver is open -- the applets would steer
    // it. Alone, it stays selectable (there is nothing else to show).
    if (sliceId == m_ftxSliceId && m_radioModel.slices().size() > 1 && m_activeSliceId != sliceId
        && m_radioModel.slice(m_activeSliceId)) {
        return;
    }

    // Auto-activate the panadapter that owns this slice
    if (m_panStack && !s->panId().isEmpty())
        m_panStack->setActivePan(s->panId());

    const int prevId = m_activeSliceId;
    m_activeSliceId = sliceId;

    // Keep the mini-pan centred on the active VFO (rebind to the new slice).
    refreshMiniPanFollow();

    // Send "slice set N active=1" only when switching to a different slice
    // (matches SmartSDR pcap — sent on VFO flag click, not on every tune).
    // Guard: don't send if triggered by the radio's own activeChanged echo
    // (m_updatingFromModel is set in the activeChanged handler). During profile
    // recall, RadioModel's profile-load hold suppresses this radio write so we
    // do not dirty the radio's restoring GUIClient session.
    if (sliceId != prevId && !m_updatingFromModel) {
        // setActive() emits activeChanged(true) synchronously before the wire
        // write (#3854 optimistic edge), re-entering the activeChanged handler
        // for a selection we are already performing. Mark the slice so that
        // handler can drop exactly this echo and nothing else.
        const int previousEdgeSliceId = m_optimisticActiveEdgeSliceId;
        m_optimisticActiveEdgeSliceId = sliceId;
        s->setActive(true);
        m_optimisticActiveEdgeSliceId = previousEdgeSliceId;
    }

    // Update RX EQ filter-cutoff guides whenever the active slice swaps —
    // the new slice may have a different mode / filter shape.
    if (sliceId != prevId)
        pushRxFilterCutoffsToEq();

#ifdef HAVE_HIDAPI
    // RC-28 F-key LEDs for slice-scoped hold actions (RIT/XIT/Lock) reflect the
    // active slice's state — refresh them when the active slice changes.
    if (sliceId != prevId)
        updateRC28Leds();
#endif
    if (sliceId != prevId && m_ax25HfPacketDecodeDialog)
        m_ax25HfPacketDecodeDialog->setAttachedSlice(s);
#ifdef HAVE_WEBSOCKETS
    if (sliceId != prevId && m_freedvReporterDialog)
        m_freedvReporterDialog->setActiveSlice(s);
#endif

    // Active slice changed → restart dwell window for the new active slice
    if (sliceId != prevId && m_bsAutoSaveTimer) {
        const int dwellSec = BandStackSettings::instance().autoSaveDwellSeconds();
        if (dwellSec > 0 && !profileLoadRadioStateWritesHeld())
            m_bsAutoSaveTimer->start(dwellSec * 1000);
        else
            m_bsAutoSaveTimer->stop();
    }

    // Update all overlay isActive flags on each slice's correct spectrum
    for (auto* sl : m_radioModel.slices()) {
        const bool isActive = (sl->sliceId() == sliceId);
        if (auto* sw = spectrumForSlice(sl))
            sw->setSliceOverlay(sl->sliceId(), sl->frequency(),
                sl->filterLow(), sl->filterHigh(), sl->isTxSlice(), isActive,
                sl->mode(), sl->rttyMark(), sl->rttyShift(),
                sl->ritOn(), sl->ritFreq(), sl->xitOn(), sl->xitFreq(),
                sl->diversity(), sl->isDiversityParent(),
                sl->isDiversityChild(), sl->diversityIndex());
    }

    // QSO recorder: track active slice for frequency/mode metadata (#1297)
    m_qsoRecorder->setSlice(s);
    // Radio-side recording is per slice, and AetherRX shows the active one.
    syncAetherRxRecordButtons();

    // Re-wire applet panel, overlay menu to the new active slice
    if (m_panStack) {
        if (auto* applet = m_panStack->panadapter(s->panId()))
            applet->setSliceId(sliceId, s->letter());
        else if (m_panStack->activeApplet())
            m_panStack->activeApplet()->setSliceId(sliceId, s->letter());
    }
    // Before setSlice(): restoring this slice's Auto SQL needs its availability.
    syncSquelchScaleToUi();
    m_appletPanel->setSlice(s);
    m_appletPanel->updateSliceButtons(m_radioModel.slices(), sliceId);
    syncFlexRxPanToAudioEngine();
    // Sync squelch line to newly active slice (handles slice switch without
    // waiting for squelchChanged signal).
    syncActiveSliceSquelchLineToSpectrums();
    syncActiveSliceAutoSquelchToSpectrums();
    auto* sw = spectrum();
    if (sw) {
        if (revealOffscreen) {
            const TuneCenteringResult result =
                revealFrequencyIfNeeded(s, s->frequency(),
                                        TuneIntent::RevealOffscreen,
                                        "setActiveSlice");
            logTunePolicyDecision("setActiveSlice", TuneIntent::RevealOffscreen,
                                  s->frequency(), s->frequency(), result);
        }

        sw->overlayMenu()->setSlice(s);

        // Sync step size from the new active slice
        if (s->stepHz() > 0) {
            sw->setStepSize(s->stepHz());
            m_appletPanel->rxApplet()->syncStepFromSlice(s->stepHz(), s->stepList());
        }

        // Switch active VFO widget display (NR2/RN2/RADE are wired permanently
        // in wireVfoWidget, no disconnect/reconnect needed)
        sw->setActiveVfoWidget(sliceId);
    } else if (s->stepHz() > 0) {
        m_appletPanel->rxApplet()->syncStepFromSlice(s->stepHz(), s->stepList());
    }

    if (m_flexControlDialog)
        syncFlexControlDialog();

    // Update filter limits for the active slice's mode
    updateFilterLimitsForMode(s->mode());

    routeCwDecoderOutput();
    refreshCwDecodeState();
    routeRttyDecoderOutput();
    refreshRttyDecodeState();

    // Update CWX/DVK indicator availability (follows the TX slice, #4173) and
    // the ASR indicator's (follows the ACTIVE slice, #4825) — this call is what
    // covers an active-slice SWITCH for ASR; the mode-change edge on a non-TX
    // active slice is handled in the modeChanged wiring.
    updateKeyerAvailability();

    // Detect band from frequency
    if (m_bandSettings.currentBand().isEmpty())
        m_bandSettings.setCurrentBand(BandSettings::bandForFrequency(s->frequency()));


    // NOTE: RADE audio mode is now driven by the TX slice (in updateDaxTxMode),
    // not the active/selected slice. Switching which slice the user is looking at
    // should not change the TX audio routing.

    updateSplitState();

    // TX follows active slice (#441) — auto-assign TX when switching slices
    if (!m_splitActive && sliceId != prevId && !s->isTxSlice()
        && AppSettings::instance().value("TxFollowsActiveSlice", "False").toString() == "True") {
        s->setTxSlice(true);
    }

    // Update MEM button target-slice badge on every overlay (#1781)
    refreshMemoryBrowsePanel();

#ifdef HAVE_HIDAPI
    // Rewire StreamDeck+ RIT/XIT state triggers when the active slice changes
    disconnect(m_sdRitConn);
    disconnect(m_sdXitConn);
    m_sdRitConn = connect(s, &SliceModel::ritChanged, this, [this](bool, int){ refreshStreamDeckLabels(); });
    m_sdXitConn = connect(s, &SliceModel::xitChanged, this, [this](bool, int){ refreshStreamDeckLabels(); });
    if (sliceId != prevId) refreshStreamDeckLabels();

    // Rewire RC-28 F-key LED refresh to the active slice's RIT/XIT/Lock state so
    // an F-key whose hold action is one of those tracks changes made by ANY
    // control, not just the RC-28 itself.
    disconnect(m_rc28RitConn);
    disconnect(m_rc28XitConn);
    disconnect(m_rc28LockConn);
    m_rc28RitConn  = connect(s, &SliceModel::ritChanged,    this, [this](bool, int){ updateRC28Leds(); });
    m_rc28XitConn  = connect(s, &SliceModel::xitChanged,    this, [this](bool, int){ updateRC28Leds(); });
    m_rc28LockConn = connect(s, &SliceModel::lockedChanged, this, [this](bool){ updateRC28Leds(); });

    // Rewire TMate 2 status LED to the active slice's Lock state, and push an
    // immediate display update so the LCD shows the new slice's frequency.
    disconnect(m_tmate2LockConn);
    disconnect(m_tmate2ModeConn);
    disconnect(m_tmate2RitConn);
    disconnect(m_tmate2XitConn);
    m_tmate2LockConn = connect(s, &SliceModel::lockedChanged, this,
                                [this](bool){ updateTMate2Status(); });
    m_tmate2ModeConn = connect(s, &SliceModel::modeChanged,   this,
                                [this](const QString&){ updateTMate2Indicators(); });
    m_tmate2RitConn  = connect(s, &SliceModel::ritChanged,    this,
                                [this](bool, int){ updateTMate2Indicators(); });
    m_tmate2XitConn  = connect(s, &SliceModel::xitChanged,    this,
                                [this](bool, int){ updateTMate2Indicators(); });
    if (sliceId != prevId) {
        updateTMate2Display();
        updateTMate2Status();
        updateTMate2Indicators();
    }
#endif

#ifdef HAVE_MQTT
    // Rewire radio state MQTT publish to the new active slice's freq/mode signals.
    disconnect(m_radioStateFreqConn);
    disconnect(m_radioStateModeConn);
    m_radioStateFreqConn = connect(s, &SliceModel::frequencyChanged,
                                   this, [this](double) { m_radioStateCoalesceTimer.start(); });
    m_radioStateModeConn = connect(s, &SliceModel::modeChanged,
                                   this, [this](const QString&) { m_radioStateCoalesceTimer.start(); });
    publishRadioStateMqtt();
#endif

#ifdef AETHER_ASR_ENABLED
    if (m_copyAssistController) { m_copyAssistController->setSelectedSlice(s); }
    // A retune (or a switch to another slice) is a new listening context — clear
    // the Copy Assist decode window so text from the old frequency doesn't linger,
    // and mark the new frequency in the transcript log.
    disconnect(m_copyAssistFreqConn);
    m_copyAssistFreqConn = connect(s, &SliceModel::frequencyChanged, this, [this](double mhz) {
        if (m_copyAssistController) {
            m_copyAssistController->onRetune(mhz);
        }
    });
    if (sliceId != prevId && m_copyAssistController) {
        m_copyAssistController->onRetune(s->frequency());
    }
#endif

    qDebug() << "MainWindow: active slice set to" << sliceId;
    ananRxNrApply();   // build 565: the noise reduction follows the selected receiver
}

// ANAN fork build 565 (operator, 21.11; his choice: "by the active receiver").
// The noise reduction methods (NR2, NR4, MNR, DFNR, RN2, BNR, NNR) run in the
// audio engine on the mixed sound -- one for the whole program. Each receiver
// keeps its own "on / off" and method; the engine is set to those of the
// receiver that is selected (a sub receiver: its owner's).
bool MainWindow::ananUsesWdspNr2() const
{
    return m_radioModel.isConnected() && !m_radioModel.usesFlexCommandPlane()
        && m_radioModel.isAnanRadio();
}

// ANAN fork build 1179 (operator, 27.12: "in CW / CWL leave only NR2 on the
// noise reduction button, no choice; in every other mode, digital ones too,
// all three"): a receiver in CW runs NR2 whatever method it has chosen (the
// choice is kept for its other modes).
static bool ananNrCwMode(const QString& mode)
{
    return AetherSDR::anan_rxdsp::isCwMode(mode);
}

// Build 1183: also notes the receiver's mode in the store (its CW memory).
static bool ananNrOwnerInCw(RadioModel& radio, int owner)
{
    for (const SliceModel* s : radio.slices())
        if (s && s->sliceId() == owner) {
            AetherSDR::anan_rxdsp::noteMode(owner, s->mode());
            return ananNrCwMode(s->mode());
        }
    return false;
}

// The method the receiver runs (on or not): in CW its CW method (NR2 or,
// build 1204, the NNR CW models), else its choice.
static QString ananNrEffectiveMethod(RadioModel& radio, int owner)
{
    return ananNrOwnerInCw(radio, owner) ? AetherSDR::anan_rxdsp::nrMethodCw(owner)
                                         : AetherSDR::anan_rxdsp::nrMethod(owner);
}

// Build 1204: the engine's switch that stands for a method -- none for the
// NNR CW models, which run only in the receiver's WDSP chain.
static QString ananEngineMethod(const QString& method)
{
    return AetherSDR::anan_rxdsp::isNnrCwMethod(method) ? QString() : method;
}

void MainWindow::ananEmnrPushAll()
{
    // ANAN fork build 587 (operator, 21.11: "users say NR2 works badly, the
    // AetherRX sliders seem to regulate nothing -- look how Thetis does it,
    // it works well there"; chosen: "as in Thetis"). Thetis' NR2 is WDSP's
    // EMNR inside each receiver: 48 kHz, 4096-point FFT, before (or after)
    // the AGC. Here the same stage, per receiver A ... D, from the RX
    // applet's store; a sub receiver follows its main one. The settings are
    // the AetherRX NR2 ones Thetis has too (gain method, NPE, AE, the post2
    // noise fill) plus the position (AppSettings "AnanNr2Position").
    if (!ananUsesWdspNr2())
        return;
    const Nr2SettingsModel::Config cfg = Nr2SettingsModel::instance().config();
    const int position = std::clamp(
        AppSettings::instance().value(QStringLiteral("AnanNr2Position"), 0).toInt(), 0, 1);
    // Build 591: NNR and DFNR of each receiver too, in its own audio
    // (Hl2AudioMixer), with the AetherRX settings of the two.
    const QVariantMap rxNrCommon{
        {QStringLiteral("nnrStrength"), NnrSettings::strength()},
        {QStringLiteral("nnrModel"), NnrSettings::model()},
        {QStringLiteral("nnrAlpha"), NnrSettings::alpha()},
        {QStringLiteral("nnrKnee"), NnrSettings::alphaKnee()},
        {QStringLiteral("nnrTau"), NnrSettings::tau()},
        {QStringLiteral("nnrMaxGain"), NnrSettings::maxGain()},
        {QStringLiteral("nnrAttackMs"), NnrSettings::smoothAttackMs()},
        {QStringLiteral("nnrReleaseMs"), NnrSettings::smoothReleaseMs()},
        {QStringLiteral("dfnrAttenDb"),
         AppSettings::instance().value(QStringLiteral("DfnrAttenLimit"), QStringLiteral("100")).toFloat()},
        {QStringLiteral("dfnrBeta"),
         AppSettings::instance().value(QStringLiteral("DfnrPostFilterBeta"), QStringLiteral("0.0")).toFloat()},
    };
    for (const SliceModel* s : m_radioModel.slices()) {
        if (!s || s->sliceId() < 0 || s->sliceId() > 3)
            continue;   // main receivers only (the subs are their clones)
        const int owner = s->sliceId();
        AetherSDR::anan_rxdsp::noteMode(owner, s->mode());   // build 1183: its CW memory
        // Build 1178: NR2 in every mode (build 1117 had turned it off in CW
        // and the digital modes). Build 1179 (operator, 27.12): in CW only
        // NR2 -- whatever the choice -- and in every other mode, the digital
        // ones too, the method chosen (NNR / DFNR as well). Build 1204: in CW
        // its CW method -- NR2 or WDSP 2.11's NNR with a CW model.
        const QString method = AetherSDR::anan_rxdsp::nrOn(owner)
            ? (ananNrCwMode(s->mode()) ? AetherSDR::anan_rxdsp::nrMethodCw(owner)
                                       : AetherSDR::anan_rxdsp::nrMethod(owner))
            : QString();
        const bool nnrCw = AetherSDR::anan_rxdsp::isNnrCwMethod(method);
        {
            QVariantMap rxNr = rxNrCommon;
            rxNr.insert(QStringLiteral("slice"), owner);
            rxNr.insert(QStringLiteral("method"),
                        (method == QLatin1String("NR2") || nnrCw) ? QString() : method);
            m_radioModel.invokeBackendExtension(QStringLiteral("hl2"), QStringLiteral("anan.rxnr"), 0, rxNr);
        }
        // Build 1204: the NNR CW models, in the receiver's WDSP chain; the
        // strength is AetherRX's NNR one.
        m_radioModel.invokeBackendExtension(QStringLiteral("hl2"), QStringLiteral("anan.nnrcw"), 0,
            QVariantMap{
                {QStringLiteral("slice"), owner},
                {QStringLiteral("on"), nnrCw},
                {QStringLiteral("slot"), method == AetherSDR::anan_rxdsp::nnrCwPremium() ? 3 : 2},
                {QStringLiteral("maskFloor"),
                 AetherSDR::Nnr::maskFloorForStrength(NnrSettings::strength())},
            });
        const bool on = method == QLatin1String("NR2");
        m_radioModel.invokeBackendExtension(QStringLiteral("hl2"), QStringLiteral("anan.emnr"), 0,
            QVariantMap{
                {QStringLiteral("slice"), owner},
                {QStringLiteral("on"), on},
                {QStringLiteral("gainMethod"), cfg.gainMethod},
                {QStringLiteral("npeMethod"), cfg.npeMethod},
                {QStringLiteral("ae"), cfg.aeFilter},
                {QStringLiteral("position"), position},
                {QStringLiteral("post2Run"), cfg.post2Run},
                // WDSP takes percent; the model keeps fractions.
                {QStringLiteral("post2Factor"), double(cfg.post2Factor) * 100.0},
                {QStringLiteral("post2Nlevel"), double(cfg.post2Nlevel) * 100.0},
                // WDSP's taper is a fraction (percent) of the 24 kHz band at
                // its 48 kHz rate; the model keeps the frequency.
                {QStringLiteral("post2Taper"),
                 int(std::lround(100.0 * double(cfg.post2TaperHz) / 24000.0))},
                {QStringLiteral("post2Rate"), double(cfg.post2DecaySeconds)},
                // Build 984 (WDSP patch 34): the MASK sliders. Smoothing is
                // AetherSDR's per-frame factor at its reference frame of 256
                // samples at 24 kHz (10.7 ms); WDSP gets the time constant,
                // so the same slider value smooths alike at EMNR's frame.
                {QStringLiteral("q"), double(cfg.qspp)},
                {QStringLiteral("gainMax"), double(cfg.gainMax)},   // build 985: Reduction
                {QStringLiteral("maskFloor"), double(cfg.gainFloor)},
                {QStringLiteral("smoothTau"),
                 (cfg.gainSmooth > 0.0f && cfg.gainSmooth < 1.0f)
                     ? -(256.0 / 24000.0) / std::log(double(cfg.gainSmooth)) : 0.0},
            });
    }
}

bool MainWindow::ananReceiverNrOn(int sliceId) const
{
    const int id = sliceId >= 0 ? sliceId : m_activeSliceId;
    if (id < 0)
        return false;
    return AetherSDR::anan_rxdsp::nrOn(AetherSDR::anan_rxdsp::ownerOf(id));
}

void MainWindow::ananSetReceiverNr(int sliceId, bool on)
{
    const int id = sliceId >= 0 ? sliceId : m_activeSliceId;
    if (id < 0)
        return;
    const int owner = AetherSDR::anan_rxdsp::ownerOf(id);
    ananNrOwnerInCw(m_radioModel, owner);   // build 1183: the memory of its mode
    AetherSDR::anan_rxdsp::setNr(owner, on, AetherSDR::anan_rxdsp::nrMethod(owner));
    if (on)
        ananReceiverNrChosen();   // build 1119: also for a receiver not selected
    // The selected receiver also switches the engine's proxies; every
    // receiver gets its own stage from the push.
    if (m_activeSliceId >= 0 && AetherSDR::anan_rxdsp::ownerOf(m_activeSliceId) == owner)
        ananRxNrApply();
    else
        ananEmnrPushAll();
    if (m_appletPanel && m_appletPanel->rxApplet())
        m_appletPanel->rxApplet()->refreshRxDspButtons();
}

void MainWindow::ananCycleReceiverNr()
{
    if (m_activeSliceId < 0)
        return;
    const int owner = AetherSDR::anan_rxdsp::ownerOf(m_activeSliceId);
    QStringList methods{QStringLiteral("NR2"), QStringLiteral("NNR")};
#ifdef HAVE_DFNR
    methods << QStringLiteral("DFNR");
#endif
    ananNrOwnerInCw(m_radioModel, owner);   // build 1183: the memory of its mode
    const bool on = AetherSDR::anan_rxdsp::nrOn(owner);
    const int idx = methods.indexOf(AetherSDR::anan_rxdsp::nrMethod(owner));
    if (ananNrOwnerInCw(m_radioModel, owner))
        // Build 1179: in CW only NR2 -- on / off, the choice kept.
        AetherSDR::anan_rxdsp::setNr(owner, !on, AetherSDR::anan_rxdsp::nrMethod(owner));
    else if (!on)
        AetherSDR::anan_rxdsp::setNr(owner, true, methods.first());
    else if (idx < 0 || idx + 1 >= methods.size())
        AetherSDR::anan_rxdsp::setNr(owner, false, AetherSDR::anan_rxdsp::nrMethod(owner));
    else
        AetherSDR::anan_rxdsp::setNr(owner, true, methods.at(idx + 1));
    if (AetherSDR::anan_rxdsp::nrOn(owner))
        ananReceiverNrChosen();   // build 1119
    ananRxNrApply();
    if (m_appletPanel && m_appletPanel->rxApplet())
        m_appletPanel->rxApplet()->refreshRxDspButtons();
}

// ANAN fork build 1119 (operator, 18.12: "each receiver must still be able
// to have its own noise reduction"): the receivers' own methods (NR2 / NNR /
// DFNR, one per receiver) and the post-processing one of the common audio
// (NR4 / MNR / RN2 / BNR) exclude each other.
void MainWindow::ananDropAllReceiverNr()
{
    if (m_radioModel.usesFlexCommandPlane())
        return;
    bool changed = false;
    for (int owner = 0; owner < 4; ++owner) {
        if (!AetherSDR::anan_rxdsp::nrOn(owner))
            continue;
        AetherSDR::anan_rxdsp::setNr(owner, false, AetherSDR::anan_rxdsp::nrMethod(owner));
        changed = true;
    }
    if (!changed)
        return;
    ananEmnrPushAll();
    if (m_appletPanel && m_appletPanel->rxApplet())
        m_appletPanel->rxApplet()->refreshRxDspButtons();
}

void MainWindow::ananReceiverNrChosen()
{
    // The mode policy must not bring a post-processing method back later
    // over the receiver's own one.
    m_aetherDspModePolicy.noteUserOverride();
    const QString post = ananPostProcessingMethod();
    if (!post.isEmpty())
        setAetherDspMethodEnabled(post, false);
}

QString MainWindow::ananRxOwnMethod() const
{
    if (!m_audio)
        return {};
    if (m_audio->nr2Enabled())
        return QStringLiteral("NR2");
    if (m_audio->nnrEnabled())
        return QStringLiteral("NNR");
    if (m_audio->dfnrEnabled())
        return QStringLiteral("DFNR");
    return {};
}

QString MainWindow::ananPostProcessingMethod() const
{
    if (!m_audio)
        return {};
    if (m_audio->nr4Enabled())
        return QStringLiteral("NR4");
    if (m_audio->mnrEnabled())
        return QStringLiteral("MNR");
    if (m_audio->rn2Enabled())
        return QStringLiteral("RN2");
    if (m_audio->nvAfxEnabled())
        return QStringLiteral("BNR");
    return {};
}

void MainWindow::ananRxNrApply()
{
    if (!m_audio || m_activeSliceId < 0 || !m_radioModel.isConnected()
        || m_radioModel.usesFlexCommandPlane())
        return;
    const int owner = AetherSDR::anan_rxdsp::ownerOf(m_activeSliceId);
    ananNrOwnerInCw(m_radioModel, owner);   // build 1183: the memory of its mode
    // Build 591: the receiver's own methods only -- the post-processing one
    // (NR4 / RN2 / BNR / MNR) is the program's and is left as it is.
    const QString current = ananRxOwnMethod();
    if (AetherSDR::anan_rxdsp::nrOnRaw(owner).isEmpty()) {
        // Never set for this receiver: it starts with what is running.
        AetherSDR::anan_rxdsp::setNr(owner, !current.isEmpty(), current);
        if (m_appletPanel && m_appletPanel->rxApplet())
            m_appletPanel->rxApplet()->refreshRxDspButtons();
        ananEmnrPushAll();
        return;
    }
    // Build 1179: what the receiver runs -- NR2 in CW (the choice kept).
    // Build 1204: as the engine's switch -- none for the NNR CW models.
    const QString wanted = AetherSDR::anan_rxdsp::nrOn(owner)
        ? ananEngineMethod(ananNrEffectiveMethod(m_radioModel, owner)) : QString();
    // Build 587/588: on an ANAN the NR2 runs in each receiver
    // (ananEmnrPushAll); the engine's NR2 is only its switch (build 588).
    ananEmnrPushAll();
    if (wanted == current)
        return;
    // The engine switches on its own thread: the store is not corrected from
    // it until it has had time to.
    m_ananRxNrGuardUntilMs = QDateTime::currentMSecsSinceEpoch() + 1500;
    if (!current.isEmpty())
        setAetherDspMethodEnabled(current, false);
    if (!wanted.isEmpty())
        setAetherDspMethodEnabled(wanted, true);
}

// The engine can be switched elsewhere (the AetherRX window, a method that
// could not start): twice a second the selected receiver's store is made to
// say what actually runs, and its button with it.
void MainWindow::ananRxNrSyncFromEngine()
{
    // Build 587: the AetherRX NR2 page shows Thetis' controls on an ANAN
    // (a dialog made later is caught on the next tick).
    {
        // Build 589: always (ANAN radios only), connected or not; the
        // engine's NR2 is the radio's from the start (AudioEngine).
        // Build 1119: and whose method the window shows.
        QString rxName;
        if (m_activeSliceId >= 0 && m_radioModel.isConnected()
            && !m_radioModel.usesFlexCommandPlane())
            rxName = QStringLiteral("Receiver %1").arg(QChar(QLatin1Char('A').unicode()
                + AetherSDR::anan_rxdsp::ownerOf(m_activeSliceId)));
        for (AetherDspWidget* w : findChildren<AetherDspWidget*>()) {
            w->setWdspNr2Mode(true);
            w->setReceiverName(rxName);
        }
    }
    if (!m_audio || m_activeSliceId < 0 || !m_radioModel.isConnected()
        || m_radioModel.usesFlexCommandPlane()
        || QDateTime::currentMSecsSinceEpoch() < m_ananRxNrGuardUntilMs)
        return;
    const int owner = AetherSDR::anan_rxdsp::ownerOf(m_activeSliceId);
    // Build 1183: the common (post-processing) methods by the selected
    // receiver's mode group.
    ananPostNrByMode();
    // Build 1179 / 1183: the engine's switch shows what the receiver runs
    // (NR2 in CW), not its choice. The receiver just gone into or out of
    // CW: the switch is set from that mode's own memory (ananRxNrApply).
    static int lastCw[4] = {-1, -1, -1, -1};
    const int cwNow = ananNrOwnerInCw(m_radioModel, owner) ? 1 : 0;   // notes the mode too
    const bool cwEdge = lastCw[owner] >= 0 && lastCw[owner] != cwNow;
    lastCw[owner] = cwNow;
    if (AetherSDR::anan_rxdsp::nrOnRaw(owner).isEmpty())
        return;   // ananRxNrApply() has not seen this receiver yet
    if (cwEdge) {
        ananRxNrApply();
        if (m_appletPanel && m_appletPanel->rxApplet())
            m_appletPanel->rxApplet()->refreshRxDspButtons();
        return;
    }
    const QString current = ananRxOwnMethod();   // build 591
    // Build 587: a receiver whose DSP was made anew gets its NR2 again.
    ananEmnrPushAll();
    const bool on = AetherSDR::anan_rxdsp::nrOn(owner);
    const QString effective = ananNrEffectiveMethod(m_radioModel, owner);
    // Build 1204: compared as the engine's switch (none for the NNR CW models).
    const QString expected = on ? ananEngineMethod(effective) : QString();
    if (current == expected)
        return;
    // A switch moved elsewhere: the memory of the mode follows it.
    if (cwNow) {
        if (current.isEmpty())
            AetherSDR::anan_rxdsp::setNr(owner, false, AetherSDR::anan_rxdsp::nrMethod(owner));
        else if (current == QLatin1String("NR2")) {
            // Build 1204: NR2 switched on elsewhere is the CW method from now on.
            AetherSDR::anan_rxdsp::setNrMethodCw(owner, QStringLiteral("NR2"));
            AetherSDR::anan_rxdsp::setNr(owner, true, AetherSDR::anan_rxdsp::nrMethod(owner));
            ananEmnrPushAll();
        } else {
            ananRxNrApply();   // NNR / DFNR not in CW
            return;
        }
    } else {
        AetherSDR::anan_rxdsp::setNr(owner, !current.isEmpty(), current);
    }
    if (m_appletPanel && m_appletPanel->rxApplet())
        m_appletPanel->rxApplet()->refreshRxDspButtons();
}

// ANAN fork build 1183 (operator, 28.12: "the common noise reductions must be
// remembered by mode, for all receivers together"; chosen: by groups, the
// selected receiver's mode; the digital group not remembered, off there).
// The common method (NR4 / MNR / RN2 / BNR, on the mixed audio) is kept for
// CW, SSB, AM and FM (AppSettings "AnanPostNr_<group>", the method or "Off");
// when the selected receiver's group changes, the one of the group left is
// stored and the new group's set (a group never kept: as it is). Digital
// modes (DIGU / DIGL / RTTY / FreeDV ...): always off, nothing kept.
// Twice a second (ananRxNrSyncFromEngine) and on the mode policy's calls.
void MainWindow::ananPostNrByMode()
{
    if (!m_audio || !m_audio->nr2External() || m_activeSliceId < 0
        || !m_radioModel.isConnected() || m_radioModel.usesFlexCommandPlane())
        return;
    const SliceModel* sl = m_radioModel.slice(m_activeSliceId);
    if (!sl)
        return;
    const QString md = sl->mode();
    QString group;
    if (AetherSDR::anan_rxdsp::isCwMode(md))
        group = QStringLiteral("CW");
    else if (md == QLatin1String("LSB") || md == QLatin1String("USB"))
        group = QStringLiteral("SSB");
    else if (md == QLatin1String("AM") || md == QLatin1String("SAM") || md == QLatin1String("DSB"))
        group = QStringLiteral("AM");
    else if (md == QLatin1String("FM") || md == QLatin1String("NFM") || md == QLatin1String("DFM"))
        group = QStringLiteral("FM");
    else
        group = QStringLiteral("DIG");
    static QString lastGroup;
    static qint64 settleUntilMs = 0;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QString current = ananPostProcessingMethod();
    auto& st = AppSettings::instance();
    const auto keyOf = [](const QString& g) { return QStringLiteral("AnanPostNr_") + g; };
    if (group == lastGroup) {
        // The operator's changes in this group are its memory (not while the
        // engine is still switching to it, nor in the digital group).
        if (group != QLatin1String("DIG") && now >= settleUntilMs) {
            const QString v = current.isEmpty() ? QStringLiteral("Off") : current;
            if (st.value(keyOf(group)).toString() != v) {
                st.setValue(keyOf(group), v);
                st.save();
            }
        }
        return;
    }
    if (!lastGroup.isEmpty() && lastGroup != QLatin1String("DIG") && now >= settleUntilMs) {
        st.setValue(keyOf(lastGroup), current.isEmpty() ? QStringLiteral("Off") : current);
        st.save();
    }
    lastGroup = group;
    QString wanted;
    if (group == QLatin1String("DIG")) {
        wanted.clear();
    } else {
        const QString v = st.value(keyOf(group)).toString();
        if (v.isEmpty())
            return;   // never kept: as it is (stored from the next tick)
        wanted = v == QLatin1String("Off") ? QString() : v;
    }
    if (wanted == current)
        return;
    settleUntilMs = now + 1500;
    m_aetherDspModePolicy.noteUserOverride();
    qCInfo(lcAudio).noquote() << "ANAN common NR for" << group << ":"
                              << (current.isEmpty() ? QStringLiteral("off") : current) << "->"
                              << (wanted.isEmpty() ? QStringLiteral("off") : wanted);
    if (!current.isEmpty())
        setAetherDspMethodEnabled(current, false);
    if (!wanted.isEmpty()) {
        // One method at a time on the mixed audio: the receiver's own goes
        // off as when a common one is chosen by hand.
        setAetherDspMethodEnabled(wanted, true);
    }
}

// Mini-pan applet: a pure view that creates no radio objects. It re-slices the
// FFT bins of the active slice's pan to a ±5 or ±10 kHz window centred on the
// slice PASSBAND (MiniPan::passbandCenterOffsetHz). No dedicated pan and no
// slice (a FLEX pan create auto-creates one); resolution is the main pan's bin
// width (#4562).

MiniPanApplet* MainWindow::miniPanApplet() const
{
    return m_appletPanel ? m_appletPanel->miniPanApplet() : nullptr;
}

void MainWindow::refreshMiniPanFollow()
{
    disconnect(m_miniPanFreqConn);
    disconnect(m_miniPanFiltConn);
    auto* applet = miniPanApplet();
    if (!applet || !m_miniPanFeedWanted) return;

    auto* s = activeSlice();
    if (!s) {
        applet->setVfoMhz(0.0);
        applet->setPassbandHz(0, 0);
        applet->scope()->updateSpectrum(QVector<float>{});
        return;
    }
    // Everything here is local: the readout and the passband shading are drawn
    // from model state, and the trace is re-sliced from bins the main pan is
    // already streaming. Nothing is sent to the radio, so tuning needs no
    // debounce -- the old "display pan set ... center=" push is gone with the
    // dedicated pan.
    //
    // A filter change moves the VIEW as well as the shading, because the window
    // is centred on the passband -- feedMiniPanFromPanFrame re-derives that from
    // the same slice on the next frame, so the two cannot disagree.
    m_miniPanFreqConn = connect(s, &SliceModel::frequencyChanged, this,
                                [this](double mhz) {
        if (auto* a = miniPanApplet()) a->setVfoMhz(mhz);
    });
    m_miniPanFiltConn = connect(s, &SliceModel::filterChanged, this,
                                [this]() {
        if (auto* cur = activeSlice(); cur)
            if (auto* a = miniPanApplet())
                a->setPassbandHz(cur->filterLow(), cur->filterHigh());
    });
    applet->setVfoMhz(s->frequency());
    applet->setPassbandHz(s->filterLow(), s->filterHigh());
}

void MainWindow::teardownMiniPanFeed()
{
    disconnect(m_miniPanFreqConn);
    disconnect(m_miniPanFiltConn);
    if (auto* a = miniPanApplet())
        a->scope()->updateSpectrum(QVector<float>{});
}

// Re-slice one main-pan FFT frame down to the mini-pan's window. The mapping
// itself lives in MiniPanReslice.h so it can be unit-tested without a radio.
void MainWindow::feedMiniPanFromPanFrame(const PanadapterModel* pan,
                                         const QVector<float>& bins)
{
    auto* applet = miniPanApplet();
    if (!applet || !pan || bins.size() < 2) return;
    auto* s = activeSlice();
    if (!s) return;

    const double panBw = pan->bandwidthMhz();
    if (panBw <= 0.0) return;

    const double span = applet->spanMhz();
    // Floor for samples outside the pan: the frame's own minimum, so the gap
    // sits at the bottom of the view instead of inventing a level.
    const float floorDbm = *std::min_element(bins.cbegin(), bins.cend());

    // Mirror the source pan's display settings so the mini-pan reads as a
    // magnifier on the main trace rather than a differently-styled second
    // opinion. Pulled per frame rather than wired signal-by-signal: the values
    // are plain member reads, the setters are change-gated, and pulling cannot
    // drift out of sync or miss a control we forgot to connect.
    //
    // FFT AVG and FFT FPS need nothing here — both are radio-side pan
    // properties ("display pan set … average=", requestPanDisplayRates), so
    // re-slicing this pan's frames already carries them.
    auto* scope = applet->scope();
    auto* sw = m_panStack ? m_panStack->spectrum(pan->panId()) : nullptr;
    if (sw) {
        // The vertical window is the WIDGET's refLevel/dynamicRange, not the
        // pan's min_dbm/max_dbm. FFT Floor slides refLevel client-side
        // (applyNoiseFloorAutoAdjust) and only pushes a damped, thresholded
        // min_dbm/max_dbm to the radio afterwards — so mirroring the model
        // tracked the radio's lagging echo instead of the scale the main pan is
        // actually drawing with, and the floor slider appeared to do nothing
        // here. refLevel is the top of the display; the range hangs below it.
        scope->setDbmRange(sw->refLevel() - sw->dynamicRange(), sw->refLevel());
        scope->setTraceAppearance(sw->fftLineColor(), sw->fftFillColor(),
                                  sw->fftFillAlpha(), sw->fftLineWidth());
        scope->setHeatMap(sw->fftHeatMap());
        scope->setShowGrid(sw->showGrid());
    } else {
        // No applet for this pan (it is not in the main stack): fall back to the
        // radio-reported range, which is the best available answer.
        scope->setDbmRange(pan->minDbm(), pan->maxDbm());
    }
    {
        // ANAN fork build 1203: the FTX mode's RX / TX bands on its receiver.
        int rxHz = 0, txHz = 0;
        double widthHz = 0.0;
        const bool ftx = ftxMiniPanMarks(s->sliceId(), &rxHz, &txHz, &widthHz);
        scope->setFtxMarks(ftx, rxHz, txHz, widthHz);
    }

    // Centre the window on the PASSBAND centre, not the carrier: on SSB the
    // carrier sits at the edge of the filter, so a carrier-centred cut spent
    // half of an already narrow view on the rejected sideband. Re-derived from
    // the slice here rather than read back off the applet, so the trace is cut
    // from this frame's actual filter state; MiniPanScope places the hairline
    // and the passband wash with the same helper.
    const double centerMhz =
        s->frequency()
        + AetherSDR::MiniPan::passbandCenterOffsetHz(s->filterLow(),
                                                     s->filterHigh()) / 1.0e6;

    // FFT Smooth and De-comb, shaped on the whole frame exactly as the main
    // trace is, so the magnifier shows the same trace the main pan draws.
    QVector<float> shaped = bins;
    if (sw) {
        sw->shapeFftTraceForMirror(shaped, panBw * 1.0e6);
    }

    scope->updateSpectrum(
        AetherSDR::MiniPan::resliceWindow(
            shaped,
            pan->centerMhz() - panBw / 2.0, panBw,
            centerMhz - span / 2.0, span,
            AetherSDR::MiniPan::kResliceOutputBins, floorDbm));
}

void MainWindow::updateFilterLimitsForMode(const QString& mode)
{
    int minHz, maxHz;
    if (mode == "LSB" || mode == "DIGL" || mode == "CWL") {
        minHz = -12000; maxHz = 0;
    } else if (mode == "AM" || mode == "SAM" || mode == "DSB") {
        minHz = -12000; maxHz = 12000;
    } else if (mode == "FM" || mode == "NFM" || mode == "DFM") {
        minHz = -12000; maxHz = 12000;
    } else {
        // USB, DIGU, CW, RTTY, etc.
        minHz = 0; maxHz = 12000;
    }
    if (auto* s = spectrum()) {
        s->setFilterLimits(minHz, maxHz);
        s->setMode(mode);
    }
}

void MainWindow::pushSliceOverlay(SliceModel* s)
{
    if (m_applyingLayout) return;
    auto* sw = spectrumForSlice(s);
    if (!sw) return;
    sw->setSliceOverlay(s->sliceId(), s->frequency(),
        s->filterLow(), s->filterHigh(), s->isTxSlice(),
        s->sliceId() == m_activeSliceId,
        s->mode(), s->rttyMark(), s->rttyShift(),
        s->ritOn(), s->ritFreq(), s->xitOn(), s->xitFreq(),
        s->diversity(), s->isDiversityParent(),
        s->isDiversityChild(), s->diversityIndex());
    sw->setSliceOverlayInCapture(s->sliceId(), s->inCapture());
}

void MainWindow::syncTxWaterfallSliceToSpectrums()
{
    SliceModel* txSlice = nullptr;
    for (auto* s : m_radioModel.slices()) {
        if (s && s->isTxSlice()) {
            txSlice = s;
            break;
        }
    }

    auto apply = [txSlice](SpectrumWidget* sw) {
        if (!sw) return;
        if (txSlice) {
            sw->setTxWaterfallSlice(txSlice->frequency(),
                                    txSlice->filterLow(),
                                    txSlice->filterHigh(),
                                    txSlice->xitOn(),
                                    txSlice->xitFreq());
        } else {
            sw->clearTxWaterfallSlice();
        }
    };

    if (m_panStack) {
        for (auto* applet : m_panStack->allApplets()) {
            if (applet)
                apply(applet->spectrumWidget());
        }
    } else if (m_panApplet) {
        apply(m_panApplet->spectrumWidget());
    }
}

void MainWindow::disableSplit()
{
    if (!m_splitActive) return;

    m_pendingSliceFrequencyEchoes.clear();
    m_splitActive = false;
    ++m_splitCreateRevision;
    const quint64 pendingCreate = std::exchange(m_splitCreateTicket, 0);
    m_radioModel.cancelSliceCreation(pendingCreate);

    // Learn this split's audio arrangement and put the RX pan back, BEFORE the
    // TX slice is destroyed below — once it is gone its values are unreadable
    // (which is also why the mirror exists at all). (#2242)
    recordSplitAudioMirror();

    // Move TX back to the RX slice
    if (SliceModel* rxSlice = m_radioModel.slice(m_splitRxSliceId);
        rxSlice && rxSlice == m_splitRxIdentity) {
        SliceModel* currentTx = m_radioModel.txSlice();
        if (!currentTx || currentTx->sliceId() == m_splitTxSliceId) { rxSlice->setTxSlice(true); }
    }

    // ANAN fork build 470: the SPLIT VFO is the backend's -- it ends it.
    if (m_radioModel.isConnected() && !m_radioModel.usesFlexCommandPlane())
        m_radioModel.invokeBackendExtension(QStringLiteral("hl2"), QStringLiteral("anan.split"), 0,
                                            QVariantMap{{QStringLiteral("on"), false}});

    // Destroy the split TX slice
    m_radioModel.removeCreatedSlice(std::exchange(m_splitCreatedSlice, {}));
    m_splitRxIdentity.clear();

    m_splitRxSliceId = -1;
    m_splitTxSliceId = -1;
    m_splitRxFrequencyMhz = 0.0;
    if (auto* sw = spectrum()) sw->setSplitPair(-1, -1);

    updateSplitState();
}

void MainWindow::resolveSplitPairs(QHash<QString, SliceModel*>& txByPan,
                                   QHash<QString, SliceModel*>& rxByPan) const
{
    // Resolve, per pan, the TX slice and its RX partner.
    txByPan.clear();
    rxByPan.clear();
    for (auto* s : m_radioModel.slices())
        if (s && s->isTxSlice())
            txByPan.insert(s->panId(), s);

    for (auto* s : m_radioModel.slices()) {
        if (!s || s->isTxSlice()) continue;       // RX candidates only
        // Skip a diversity CHILD (#3980): it shares the parent's pan and would
        // be badged SPLIT, and acting on that would transmit on the wrong
        // slice. Not the parent, which can be a real split partner to a
        // separate TX slice on the same pan (2-SCU radios).
        if (s->diversity() && s->isDiversityChild()) continue;
        if (!txByPan.contains(s->panId())) continue;  // need a distinct TX slice here
        auto*& chosen = rxByPan[s->panId()];      // default-inserts nullptr
        // Prefer the GUI-tracked RX (exact pairing for the SPLIT button), then the
        // active slice, otherwise the first distinct RX slice found on the pan.
        if (!chosen) chosen = s;
        else if (chosen->sliceId() == m_splitRxSliceId) continue;  // already best
        else if (s->sliceId() == m_splitRxSliceId) chosen = s;
        else if (s->sliceId() == m_activeSliceId)  chosen = s;
    }
}

void MainWindow::updateSplitState()
{
    // Derive the split-pair visualization from model truth so the panadapter
    // reflects split regardless of who initiated it — GUI button, rigctld, CAT,
    // TCI, or front panel. A slice is "TX-in-split" when it is the TX slice and a
    // distinct RX slice shares its panadapter; that RX slice is "RX-in-split".
    // (#3726) This drops the rendering dependence on the GUI-only m_splitActive/
    // m_splitTxSliceId/m_splitRxSliceId flags — those still drive the SWAP/teardown
    // *actions*, which need the GUI-created TX slice id. Consistent with RFC #3715:
    // consumers derive from the model, not per-consumer state.

    QHash<QString, SliceModel*> txByPan;     // panId -> TX slice
    QHash<QString, SliceModel*> rxByPan;     // panId -> chosen RX partner
    resolveSplitPairs(txByPan, rxByPan);

    auto applyToSpectrum = [&](SpectrumWidget* sw) {
        if (!sw) return;
        int pairRxId = -1, pairTxId = -1;
        // ANAN fork builds 472-476: a receiver (slice 0 / 1) and its SPLIT VFO
        // (slice 6 / 7, "A'" / "B'") are a pair for the flags' placement
        // whichever of the two transmits. The owner's flag is as it always
        // was but for its SPLIT text (bright while its split is on) and TX,
        // which switches between the two on every click; the SPLIT VFO's
        // flag is the reduced one, its VFO name is SWAP (the frequencies
        // change places, the names stay).
        constexpr int kAnanSplitUiBase = 6;   // Hl2Backend::kSplitUiBase
        const bool anan = !m_radioModel.usesFlexCommandPlane();
        // Build 511 (operator, 19.11): SPLIT on a receiver's flag is an
        // indicator again -- lit while transmit is assigned to anything but
        // receiver A (B, C, D or a sub receiver), on every receiver's flag. A
        // click on the lit label puts transmit back on A (the splitToggled
        // handler); the sub receivers are switched by "SubRX" of the side menu.
        bool txOffBase = false;
        if (anan) {
            for (auto* t : m_radioModel.slices()) {
                if (t && t->isTxSlice() && t->sliceId() != 0)
                    txOffBase = true;
            }
        }
        for (auto* s : m_radioModel.slices()) {
            auto* w = sw->vfoWidget(s->sliceId());
            if (!w) continue;
            if (anan) {
                const int id = s->sliceId();
                const bool isSub = id >= kAnanSplitUiBase && id < kAnanSplitUiBase + 2;
                const int ownerId = isSub ? id - kAnanSplitUiBase : id;
                SliceModel* owner = (ownerId == 0 || ownerId == 1) ? m_radioModel.slice(ownerId) : nullptr;
                SliceModel* sub = owner ? m_radioModel.slice(kAnanSplitUiBase + ownerId) : nullptr;
                const bool inPair = owner && sub && sw->vfoWidget(owner->sliceId())
                                    && sw->vfoWidget(sub->sliceId());
                w->setSplitVfoMode(isSub);
                // Build 477 (operator): SWAP moves the frequencies only; each
                // VFO keeps its name.
                w->setVfoName(QString());
                w->setSplitTextLit(txOffBase);
                // Build 511: receiver A is the base receiver and is never closed.
                w->setCloseToolTip(id == 0
                    ? tr("Receiver A is the base receiver: it cannot be closed")
                    : QString());
                w->setTxPartner(!inPair ? nullptr : isSub ? owner : sub);
                w->setSubSlice(nullptr);
                if (inPair) {
                    pairRxId = owner->sliceId();
                    pairTxId = sub->sliceId();
                }
                continue;
            }
            auto* tx = txByPan.value(s->panId(), nullptr);
            auto* rx = rxByPan.value(s->panId(), nullptr);
            const bool paired   = (tx && rx);
            const bool isTxSlice = paired && (s == tx);
            const bool isRxSplit = paired && (s == rx);
            w->setSplitVfoMode(false);
            w->setVfoName(QString());
            w->setTxPartner(nullptr);
            w->updateSplitBadge(isTxSlice, isRxSplit);
            if (paired) { pairTxId = tx->sliceId(); pairRxId = rx->sliceId(); }
        }
        sw->setSplitPair(pairRxId, pairTxId);
    };

    if (m_panStack) {
        for (auto* applet : m_panStack->allApplets()) {
            if (!applet) continue;
            applyToSpectrum(applet->spectrumWidget());
            // Build 511: the panadapter of the ANAN's base receiver A is
            // never closed; its close button says so.
            if (auto* cb = applet->closeButton()) {
                const QString tip = ananBaseReceiverPan(applet->panId())
                    ? tr("Receiver A is the base receiver: its panadapter cannot be closed")
                    : tr("Close panadapter");
                if (cb->toolTip() != tip)
                    cb->setToolTip(tip);
            }
        }
    } else if (auto* sw = spectrum()) {
        applyToSpectrum(sw);
    }
}

// ── Per-panadapter signal wiring ──────────────────────────────────────────────
// Called once per PanadapterApplet. Connects the SpectrumWidget and its
// OverlayMenu signals to RadioModel, TnfModel, and MainWindow handlers.
// In multi-pan mode (Phase 6+), called for each new panadapter.

void MainWindow::reassertUnmutedSliceAudioForPan(const QString& panId)
{
    const auto slices = m_radioModel.slices();
    if (slices.size() <= 1) return;

    for (auto* slice : slices) {
        if (!slice || slice->panId() != panId || slice->audioMute())
            continue;

        // A KiwiSDR-replaced slice shows unmuted (the Kiwi stream is the audio)
        // but the Flex slice must stay muted on the radio. Its visible
        // audioMute() is false, so without this guard a band-change reassert
        // would blast audio_mute=0 and fight the replacement (the status parser
        // re-mutes it, but that is a needless round-trip and a brief unmute
        // glitch). Retaining the Kiwi across a band change (#4158) requires
        // leaving these muted. flexAudioMute() carries the true radio mute.
        if (slice->externalReceiveReplacementActive()) {
            continue;
        }

        // The model already shows unmuted, so SliceModel::setAudioMute(false)
        // would no-op. Send the command directly to rebuild radio audio routing.
        m_radioModel.sendCommand(
            QString("slice set %1 audio_mute=0").arg(slice->sliceId()));
    }
}

void MainWindow::onMuteAllSlicesToggle()
{
    const auto slices = m_radioModel.slices();

    // Determine intent: mute all if any owned slice is currently unmuted,
    // otherwise unmute all.  RadioModel::slices() returns only owned slices
    // (foreign clients' slices are deleted from m_slices on client_handle).
    bool anyUnmuted = false;
    for (const SliceModel* s : slices) {
#ifdef HAVE_RADE
        if (s && s->sliceId() == m_radeSliceId) continue;  // RADE owns its mute
#endif
        if (s && !s->audioMute()) { anyUnmuted = true; break; }
    }

    for (SliceModel* s : slices) {
#ifdef HAVE_RADE
        // Skip the RADE-managed slice in both directions.
        // Muting: the RADE slice is already forced muted by activateRADE();
        //   setAudioMute(true) would no-op, but skipping is clearer intent.
        // Unmuting: setAudioMute(false) would break RADE's audio gating and
        //   corrupt m_radePrevMute's restore value on deactivateRADE().
        if (s && s->sliceId() == m_radeSliceId) continue;
#endif
        if (s) s->setAudioMute(anyUnmuted);
    }
}

void MainWindow::setActivePanApplet(PanadapterApplet* applet)
{
    if (applet == m_panApplet) return;
    m_panApplet = applet;

    // Re-target the decoders to the new active pan, then refresh so the moved
    // panel becomes visible on the new target and is cleared on every other pan.
    // route*() only hides the old target; refresh*() decides visibility from the
    // active slice — pairing them here means every caller stays consistent
    // without having to remember the follow-up refresh (#4409).
    routeCwDecoderOutput();
    routeRttyDecoderOutput();
    refreshCwDecodeState();
    refreshRttyDecodeState();
}

// Route CW decoder text/stats output to the pan that owns the active slice,
// so decoded text appears in the correct pan's CW widget (#864).
void MainWindow::routeCwDecoderOutput()
{
    if (m_cwAudio) { m_cwAudio->setSlice(activeSlice()); }
    // Determine which applet should receive CW decoder output:
    // the pan that owns the active audio slice (whose audio feeds the decoder).
    PanadapterApplet* target = nullptr;
    if (auto* s = activeSlice(); s && m_panStack && !s->panId().isEmpty())
        target = m_panStack->panadapter(s->panId());
    if (!target)
        target = m_panApplet;  // fallback to active pan

    if (target == m_cwDecoderApplet) return;

    // Disconnect from old applet
#ifdef HAVE_MQTT
    disconnect(m_cwStatsConn);
#endif
    if (m_cwDecoderApplet) {
        // A panel can still be visible when startup status ordering moves the
        // decoder target. Hide it before dropping ownership so a later refresh
        // cannot leave an orphaned CW dock on the old pan (#4409).
        m_cwDecoderApplet->setCwPanelVisible(false);
#ifdef HAVE_CW_RX_BACKENDS
        disconnect(m_cwDecoderApplet, &PanadapterApplet::cwEngineChanged,
                   this, &MainWindow::selectCwRxBackend);
        disconnect(m_cwDecoderApplet, &PanadapterApplet::cwModelActionRequested,
                   this, &MainWindow::cwRxModelAction);
        disconnect(m_cwDecoderApplet, &PanadapterApplet::cwPanelCloseRequested,
                   this, &MainWindow::stopCwRx);
#endif
        disconnect(&m_cwDecoder, &CwRxModel::textDecoded,
                   m_cwDecoderApplet, &PanadapterApplet::appendCwText);
        disconnect(&m_cwDecoderTx, &CwDecoder::textDecoded,
                   m_cwDecoderApplet, &PanadapterApplet::appendCwTextTx);
        disconnect(&m_cwDecoder, &CwRxModel::statsUpdated,
                   m_cwDecoderApplet, &PanadapterApplet::setCwStats);
        if (auto* pb = m_cwDecoderApplet->lockPitchButton())
            disconnect(pb, &QPushButton::toggled,
                       &m_cwDecoder, &CwRxModel::lockPitch);
        if (auto* sb = m_cwDecoderApplet->lockSpeedButton())
            disconnect(sb, &QPushButton::toggled,
                       &m_cwDecoder, &CwRxModel::lockSpeed);
        disconnect(m_cwDecoderApplet, &PanadapterApplet::pitchRangeChanged,
                   &m_cwDecoder, &CwRxModel::setPitchRange);
        disconnect(m_cwDecoderApplet, &PanadapterApplet::speedRangeChanged,
                   &m_cwDecoder, &CwRxModel::setSpeedRange);
        disconnect(m_cwDecoderApplet, &PanadapterApplet::cwPanelCloseRequested,
                   this, &MainWindow::stopCwRx);
        disconnect(m_cwDecoderApplet, &PanadapterApplet::cwPanelCloseRequested,
                   &m_cwDecoderTx, &CwDecoder::stop);
        disconnect(m_cwDecoderApplet, &PanadapterApplet::cwRxTextDisplayed,
                   &m_cwCallsignSpotter, &CwCallsignSpotter::feedText);
    }

    // Text from the old applet's stream must never concatenate with the
    // new one's — a station boundary, as far as the spotter is concerned.
    m_cwCallsignSpotter.clear();
    clearLiveCwContact();

    m_cwDecoderApplet = target;

    // Connect to new applet
    if (m_cwDecoderApplet) {
        // Each pan builds its own range sliders; the decoder's ranges are one
        // shared setting, so the target shows the saved ones before they are pushed.
        m_cwDecoderApplet->restoreCwRanges();
        connect(&m_cwDecoder, &CwRxModel::textDecoded,
                m_cwDecoderApplet, &PanadapterApplet::appendCwText);
        // TX-side decoded text routes to a separate slot so the panel
        // can render it with a [TX] prefix and distinct color (#2417).
        connect(&m_cwDecoderTx, &CwDecoder::textDecoded,
                m_cwDecoderApplet, &PanadapterApplet::appendCwTextTx);
        connect(&m_cwDecoder, &CwRxModel::statsUpdated,
                m_cwDecoderApplet, &PanadapterApplet::setCwStats);
#ifdef HAVE_MQTT
        m_cwStatsConn = connect(&m_cwDecoder, &CwRxModel::statsUpdated,
                this, [this](float pitchHz, float speedWpm) {
            m_cwLastPitchHz   = pitchHz;
            m_cwLastSpeedWpm  = speedWpm;
        });
#endif
        connect(m_cwDecoderApplet->lockPitchButton(), &QPushButton::toggled,
                &m_cwDecoder, &CwRxModel::lockPitch);
        connect(m_cwDecoderApplet->lockSpeedButton(), &QPushButton::toggled,
                &m_cwDecoder, &CwRxModel::lockSpeed);
        connect(m_cwDecoderApplet, &PanadapterApplet::pitchRangeChanged,
                &m_cwDecoder, &CwRxModel::setPitchRange);
        m_cwDecoder.setPitchRange(m_cwDecoderApplet->pitchRangeLow(),
                                  m_cwDecoderApplet->pitchRangeHigh());
        connect(m_cwDecoderApplet, &PanadapterApplet::speedRangeChanged,
                &m_cwDecoder, &CwRxModel::setSpeedRange);
        m_cwDecoder.setSpeedRange(m_cwDecoderApplet->speedRangeLow(),
                                  m_cwDecoderApplet->speedRangeHigh());
        connect(m_cwDecoderApplet, &PanadapterApplet::cwPanelCloseRequested,
                this, &MainWindow::stopCwRx);
        connect(m_cwDecoderApplet, &PanadapterApplet::cwPanelCloseRequested,
                &m_cwDecoderTx, &CwDecoder::stop);
        connect(m_cwDecoderApplet, &PanadapterApplet::cwRxTextDisplayed,
                &m_cwCallsignSpotter, &CwCallsignSpotter::feedText);
    }
    refreshCwInputStatus();
}

// Recompute the CW decoder run state, panel visibility, and the
// AudioEngine TX-side sidetone tap (#2417).  Single chokepoint so the
// independent RX/TX toggles, MOX edges, and slice-mode changes all
// converge on the same decision tree.
// RTTY decoder routing lives in MainWindow_DigitalModes.cpp (#3351 Phase 1e).
void MainWindow::setDecoderPanelVisibleOnly(
    PanadapterApplet* target, bool shouldShow,
    void (PanadapterApplet::*setter)(bool))
{
    // Exactly one panel — the current decoder target — may be visible; every
    // other applet is hidden so a target moved during startup status ordering
    // can't leave an orphaned decoder dock behind (#4409).
    if (m_panStack) {
        for (PanadapterApplet* applet : m_panStack->allApplets()) {
            if (applet)
                (applet->*setter)(applet == target && shouldShow);
        }
    } else if (target) {
        (target->*setter)(shouldShow);
    }
}

void MainWindow::refreshCwDecodeState()
{
    const bool rxOn = CwDecodeSettings::rxEnabled();
    const bool txOn = CwDecodeSettings::txEnabled();
    const bool anyOn = rxOn || txOn;

    auto* s = activeSlice();
    const bool isCw = s && isCwMode(s->mode());

    // Panel is visible only in CW receive mode — the operator's CW
    // text view is anchored to a CW slice's panadapter.  TX-side
    // decode is shown in the same panel, so if there's no CW slice in
    // view, there's no panel either.
    setDecoderPanelVisibleOnly(m_cwDecoderApplet, isCw && anyOn,
                               &PanadapterApplet::setCwPanelVisible);

    // RX decoder runs only when RX-decode is on and the operator is
    // listening to a CW slice.  Non-CW slices feed unrelated audio,
    // and the panel is hidden anyway.
#ifdef HAVE_CW_RX_BACKENDS
    refreshCwRxBackend();
#endif
    const bool shouldRunRx = isCw && rxOn;
    if (m_cwAudio) {
        m_cwAudio->setSlice(s);
        m_cwAudio->setEnabled(shouldRunRx);
    }
    if (shouldRunRx && !m_cwDecoder.isRunning())
        m_cwDecoder.start();
    else if (!shouldRunRx && m_cwDecoder.isRunning())
        m_cwDecoder.stop();

    // TX decoder runs whenever TX-decode is enabled — the worker
    // sleeps on its ring buffer between transmissions, so leaving it
    // up costs almost nothing and avoids a start/stop hiccup on every
    // MOX edge.
    if (txOn && !m_cwDecoderTx.isRunning())
        m_cwDecoderTx.start();
    else if (!txOn && m_cwDecoderTx.isRunning())
        m_cwDecoderTx.stop();

    // Feed the TX decoder the operator's known pitch + speed from the
    // P/CW applet rather than letting ggmorse auto-detect — for TX-self
    // decode we already know exactly what's being keyed, and detection
    // off the short sidetone bursts is unreliable (gave 55 WPM readouts
    // and fragmented single-letter output on 20 WPM keying). (#2417)
    if (txOn) {
        const auto& tm = m_radioModel.transmitModel();
        if (tm.cwPitch() > 0 && tm.cwSpeed() > 0)
            m_cwDecoderTx.setKnownParameters(
                static_cast<float>(tm.cwPitch()),
                static_cast<float>(tm.cwSpeed()));
    }

    // Gate the sidetone tap solely on txOn.  An earlier version also AND'd
    // with isMox() || isTransmitting() but CLAUDE.md is explicit: the
    // radio never sends mox= in transmit status, and CW keying goes
    // through the netcw UDP stream which doesn't necessarily flip the
    // interlock state machine either — so any MOX-based gate would
    // suppress the tap during CW keying.  The sidetone generator already
    // self-gates: it only produces audio bursts when the operator is
    // keying, and fills silence buffers between.  ggmorse handles the
    // silence fine.
    if (m_audio)
        m_audio->setCwDecodeTxTapEnabled(txOn);
}

// wirePanadapter() / revealFrequencyIfNeeded() / panFollowVfo() / wireVfoWidget() lives in MainWindow_Wiring.cpp (#3351 Phase 1d).
void MainWindow::updateNr2Availability()
{
    bool opusActive = (m_radioModel.audioCompressionParam() == "opus");
    const QString tooltip = opusActive
        ? "NR2 is not available with compressed (SmartLink) audio"
        : "Client-side spectral noise reduction (Ephraim-Malah MMSE). Right-click for NR2 settings.";

    // If Opus just became active and NR2 is running, disable it
    if (opusActive && m_audio->nr2Enabled()) {
        QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setNr2Enabled(false); });
        statusBar()->showMessage("NR2 disabled — not available with compressed (SmartLink) audio", 4000);
    }

    // Update the NR2 selector in the AetherDSP applet — the only
    // remaining surface for client-side NR controls.  The modeless
    // AetherRxDialog is created on demand and owns its own enable
    // sync via nr2EnabledChanged + setEnabled-on-show.
    if (auto* a = m_appletPanel ? m_appletPanel->clientRxDspApplet() : nullptr) {
        if (auto* w = a->widget())
            w->setNr2Available(!opusActive, tooltip);
    }
}

void MainWindow::enableNr2WithWisdom()
{
    // ANAN fork build 588 (operator, 21.11: "boldly turn the old NR2 off,
    // and let the buttons switch the new one"): on an ANAN every NR2 button
    // and shortcut comes here -- the NR2 is the radio's WDSP EMNR (build
    // 587), the client one with its FFTW wisdom is not used.
    // Build 589: always -- the fork drives ANAN radios only, so with no
    // radio connected yet the button keeps its state for the receivers.
    if (m_audio) {
        QMetaObject::invokeMethod(m_audio, [audio = m_audio]() {
            audio->setNr2External(true);
            audio->setNr2Enabled(true);
        });
        return;
    }
    // Single-session guard for all NR2 entry points: a second request
    // mid-generation would start a second generateWisdom() worker racing on
    // the wisdom files (SpectralNR.cpp). Not cleared on cancel, which takes
    // effect only when the current FFTW_PATIENT plan finishes (minutes for
    // size 262144); the QPointer clears when the dialog is deleted.
    if (m_nr2WisdomDialog) {
        m_nr2WisdomDialog->show();
        m_nr2WisdomDialog->raise();
        return;
    }

    if (AudioEngine::needsWisdomGeneration()) {
        const auto cancelled = std::make_shared<std::atomic_bool>(false);
        const auto result = std::make_shared<std::atomic<int>>(
            static_cast<int>(SpectralNR::WisdomResult::Failed));

        // The window shows progress and takes the cancel; the worker reads
        // `cancelled`, which the window's cancel and shutdown both set.
        auto* dlg = new Nr2WisdomDialog(this);
        connect(dlg, &Nr2WisdomDialog::cancelRequested, this,
                [cancelled]() { cancelled->store(true); });
        m_nr2WisdomDialog = dlg;
        dlg->show();

        const QPointer<Nr2WisdomDialog> dlgGuard(dlg);
        auto* thread = QThread::create([cancelled, result, dlgGuard]() {
            const auto wisdomResult = AudioEngine::generateWisdom(
                [cancelled, dlgGuard](int step, int total, const std::string& desc) {
                    if (!dlgGuard) {
                        return;
                    }
                    if (cancelled->load()) {
                        return;
                    }
                    int pct = total > 0 ? (step * 100 / total) : 0;
                    QString d = QString::fromStdString(desc);
                    QMetaObject::invokeMethod(dlgGuard.data(), [dlgGuard, pct, d]() {
                        if (!dlgGuard) {
                            return;
                        }
                        if (!d.isEmpty()) {
                            dlgGuard->setStepDescription(d);
                        } else {
                            dlgGuard->setProgress(pct);
                        }
                    });
                },
                [cancelled]() { return cancelled->load(); });
            result->store(static_cast<int>(wisdomResult));
        });
        m_nr2WisdomThread = thread;
        m_nr2WisdomCancel = cancelled;
        connect(thread, &QThread::finished, this, [this, dlg, thread, result]() {
            m_nr2WisdomCancel.reset();
            const auto wisdomResult =
                static_cast<SpectralNR::WisdomResult>(result->load());
            const bool ready = wisdomResult == SpectralNR::WisdomResult::Ready
                            || wisdomResult == SpectralNR::WisdomResult::Generated;

            if (!ready) {
                dlg->showResult(wisdomResult == SpectralNR::WisdomResult::Cancelled
                    ? Nr2WisdomDialog::Outcome::Canceled
                    : Nr2WisdomDialog::Outcome::Failed);
                if (auto* a = m_appletPanel ? m_appletPanel->clientRxDspApplet() : nullptr) {
                    if (auto* w = a->widget()) {
                        w->syncFromEngine();
                    }
                }
                if (m_rxDialog) {
                    m_rxDialog->syncFromEngine();
                }
                statusBar()->showMessage("NR2 was not enabled; audio is unchanged", 4000);
                QTimer::singleShot(800, this, [dlg, thread]() {
                    dlg->accept();
                    dlg->deleteLater();
                    thread->deleteLater();
                });
                return;
            }

            dlg->showResult(Nr2WisdomDialog::Outcome::Complete);
            QTimer::singleShot(800, this, [this, dlg, thread]() {
                dlg->accept();
                dlg->deleteLater();
                thread->deleteLater();
                QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setNr2Enabled(true); });
            });
        });
        thread->start();
    } else {
        QMetaObject::invokeMethod(m_audio, [this]() { m_audio->setNr2Enabled(true); });
    }
}

SpectrumWidget* MainWindow::spectrum() const
{
    return m_panStack ? m_panStack->activeSpectrum()
                      : (m_panApplet ? m_panApplet->spectrumWidget() : nullptr);
}

// ── UI Scale helpers ────────────────────────────────────────────────────
// Duplicated in AutomationServer::doScale (bridge can't include GUI
// headers) — if a step is added here, add it there too.
static constexpr int kScaleSteps[] = {75, 85, 100, 110, 125, 150, 175, 200};
static constexpr int kScaleStepCount = sizeof(kScaleSteps) / sizeof(kScaleSteps[0]);

void MainWindow::applyUiScale(int pct)
{
    int current = AppSettings::instance().value("UiScalePercent", "100").toInt();
    if (pct == current)
        return;

    AppSettings::instance().setValue("UiScalePercent", QString::number(pct));
    AppSettings::instance().save();

    auto answer = FramelessMessageBox::question(this, "UI Scale",
        QString("UI scale changed to %1%. Restart AetherSDR now to apply?").arg(pct),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
    if (answer == QMessageBox::Yes) {
#ifdef Q_OS_MACOS
        // On macOS, relaunch via 'open -n' so the .app bundle is activated through
        // Launch Services — direct binary exec bypasses the bundle, causing dock
        // duplication and incorrect activation policy in notarized builds.
        // Walk up from the binary (Foo.app/Contents/MacOS/Foo) to the bundle root.
        QDir d = QFileInfo(QCoreApplication::applicationFilePath()).dir(); // .../MacOS
        d.cdUp();  // .../Contents
        d.cdUp();  // .../Foo.app  (or plain build dir in dev)
        if (d.dirName().endsWith(".app")) {
            QStringList openArgs = {"-n", d.absolutePath()};
            const QStringList childArgs = QCoreApplication::arguments().mid(1);
            if (!childArgs.isEmpty())
                openArgs << "--args" << childArgs;
            QProcess::startDetached("open", openArgs);
        } else {
            QProcess::startDetached(QCoreApplication::applicationFilePath(),
                                    QCoreApplication::arguments().mid(1));
        }
#else
        QProcess::startDetached(QCoreApplication::applicationFilePath(),
                                QCoreApplication::arguments().mid(1));
#endif
        QCoreApplication::quit();
    }
}

void MainWindow::stepUiScale(int direction)
{
    int current = AppSettings::instance().value("UiScalePercent", "100").toInt();
    // Find nearest step in the requested direction
    int best = current;
    if (direction > 0) {
        for (int i = 0; i < kScaleStepCount; ++i) {
            if (kScaleSteps[i] > current) { best = kScaleSteps[i]; break; }
        }
    } else {
        for (int i = kScaleStepCount - 1; i >= 0; --i) {
            if (kScaleSteps[i] < current) { best = kScaleSteps[i]; break; }
        }
    }
    if (best != current)
        applyUiScale(best);
}

void MainWindow::setAppletPanelDockedLeft(bool left)
{
    if (!m_splitter || !m_appletPanel || !m_panStack)
        return;

    // Move m_appletPanel either before m_panStack (left dock) or to the end
    // (right dock).  insertWidget()/addWidget() on an already-attached child
    // reparents it to the new index without destroy/recreate.
    //
    // Both calls must be skipped when the panel is ALREADY on the requested
    // wall, because neither is idempotent: insertWidget() detaches the panel
    // first, which shifts the centre widget down one index, so re-inserting
    // at the now-stale panIdx drops the panel on the far side and silently
    // flips the dock.  Re-asserting the current side is a legitimate call
    // (it happens on un-float and on restore), so the guard lives here
    // rather than in the callers.
    //
    // Rebase note (#4906 onto the #4941 canvas trunk): the reference widget
    // is centralPanWidget() — the workspace canvas when the mode is on, the
    // pan stack otherwise — not m_panStack, which leaves the splitter
    // entirely in canvas mode.
    const int panIdx    = m_splitter->indexOf(centralPanWidget());
    const int appletIdx = m_splitter->indexOf(m_appletPanel);
    if (panIdx < 0) return;
    const bool alreadyOnWall =
        appletIdx >= 0 && (left ? appletIdx < panIdx : appletIdx > panIdx);
    if (!alreadyOnWall) {
        if (left) m_splitter->insertWidget(panIdx, m_appletPanel);
        else      m_splitter->addWidget(m_appletPanel);
    }

    // Re-apply stretch/collapse rules by widget identity (indices shifted).
    for (int i = 0; i < m_splitter->count(); ++i) {
        QWidget* w = m_splitter->widget(i);
        m_splitter->setStretchFactor(i, w == centralPanWidget() ? 1 : 0);
        m_splitter->setCollapsible(i, false);
    }

    // QSplitter sizes are per index and do not follow moved widgets, so
    // reassign by widget identity using the panel's fixed width. During
    // buildUI() (#2704) the splitter has width 0; fall back to width(), as
    // buildUI() does.
    int total = m_splitter->width();
    if (total <= 0)
        total = width();
    if (total > 0) {
        const int appletW = m_appletPanel->maximumWidth();
        const int centerW = qMax(200, total - appletW);
        QList<int> newSizes(m_splitter->count(), 0);
        for (int i = 0; i < m_splitter->count(); ++i) {
            QWidget* w = m_splitter->widget(i);
            if (w == centralPanWidget())  newSizes[i] = centerW;
            else if (w == m_appletPanel)  newSizes[i] = appletW;
        }
        m_splitter->setSizes(newSizes);
    }

    // Scroll bar to the outside edge: against the window edge when docked
    // left, default position (right of the panel) when docked right.
    m_appletPanel->setScrollBarOnLeft(left);

    AppSettings::instance().setValue("AppletPanelDockedLeft", left ? "True" : "False");
    AppSettings::instance().save();

    // Everything above changed geometry and NOTHING invalidated, which is the
    // whole of the see-through-strip bug: the panel does not resize when it
    // changes walls, it TRANSLATES, so the panadapter has to slide the same
    // 260 px the other way.  The strip the pan slides into is covered by the
    // pan alone, and its swapchain can still be sized for the transient
    // layout — so that strip is painted by nobody (stale pixels in the
    // opaque window; the desktop, back when it was translucent).  Docking RIGHT never
    // showed it because there the strip needing new cover is taken by the
    // applet panel, an ordinary widget that paints correctly; that asymmetry
    // is why the report was always "panel on the left".
    // Scoped to an actual wall change.  applyAppletPanelState() routes show,
    // hide, un-float, pop-out, Ctrl+Shift+S and the bridge verb all through
    // this function, and refreshAfterLayoutShift() is a per-panadapter native
    // re-realize — far too expensive to pay on transitions where no panadapter
    // moved.  It is also the wrong moment on the hide path, which applies
    // visibility after this returns.
    if (!alreadyOnWall) {
        if (m_panStack)
            m_panStack->refreshAfterLayoutShift();
        if (m_splitter)
            m_splitter->update();
    }

    if (m_titleBar)
        m_titleBar->setAppletDockState(m_appletPanel->isVisible(), left);
    placeSecondPanel();   // build 894: the second panel on the other wall
}

// ── ANAN fork build 894: two side panels ────────────────────────────────────

bool MainWindow::dualPanelsAllowed() const
{
    return AppSettings::instance().value(QStringLiteral("ShowTwoSidePanels"),
                                         QStringLiteral("False")).toString()
           == QLatin1String("True");
}

void MainWindow::setDualPanels(bool on, bool persist)
{
    if (!m_appletPanel)
        return;
    on = on && dualPanelsAllowed();
    if (on && m_appletPanelFloatWindow)
        toggleAppletPanelFloating(false);   // two panels are always docked
    if (persist) {
        AppSettings::instance().setValue(QStringLiteral("AppletPanelDual"),
                                         on ? QStringLiteral("True") : QStringLiteral("False"));
        AppSettings::instance().save();
    }
    if (on != m_dualPanelsActive) {
        m_dualPanelsActive = on;
        m_appletPanel->setDualMode(on);
        placeSecondPanel();
    }
    updateDualTitleBar();
}

void MainWindow::placeSecondPanel()
{
    QWidget* second = m_appletPanel ? m_appletPanel->secondPanel() : nullptr;
    if (!second || !m_splitter)
        return;
    const int secondIdx = m_splitter->indexOf(second);
    if (!m_dualPanelsActive || m_appletPanelFloatWindow) {
        if (secondIdx >= 0) {
            // Out of the splitter, so its slot count is what the rest of
            // this window expects of one-panel mode.
            second->hide();
            second->setParent(m_appletPanel);
            if (m_panStack)
                m_panStack->refreshAfterLayoutShift();
        }
        return;
    }
    const int panIdx = m_splitter->indexOf(centralPanWidget());
    const int appletIdx = m_splitter->indexOf(m_appletPanel);
    if (panIdx < 0 || appletIdx < 0)
        return;
    const bool mainLeft = appletIdx < panIdx;
    const bool rightPlace = secondIdx >= 0 && (mainLeft ? secondIdx > panIdx : secondIdx < panIdx);
    if (!rightPlace) {
        if (mainLeft)
            m_splitter->addWidget(second);   // right wall
        else
            m_splitter->insertWidget(m_splitter->indexOf(centralPanWidget()), second);   // left wall
    }
    m_appletPanel->setScrollBarOnLeft(mainLeft);   // each bar on its outside edge
    second->setVisible(m_appletPanel->isVisible());
    for (int i = 0; i < m_splitter->count(); ++i) {
        QWidget* w = m_splitter->widget(i);
        m_splitter->setStretchFactor(i, w == centralPanWidget() ? 1 : 0);
        m_splitter->setCollapsible(i, false);
    }
    int total = m_splitter->width();
    if (total <= 0)
        total = width();
    if (total > 0) {
        const int appletW = m_appletPanel->isVisible() ? m_appletPanel->maximumWidth() : 0;
        const int secondW = second->isVisible() ? second->maximumWidth() : 0;
        const int centerW = qMax(200, total - appletW - secondW);
        QList<int> sizes(m_splitter->count(), 0);
        for (int i = 0; i < m_splitter->count(); ++i) {
            QWidget* w = m_splitter->widget(i);
            if (w == centralPanWidget())  sizes[i] = centerW;
            else if (w == m_appletPanel)  sizes[i] = appletW;
            else if (w == second)         sizes[i] = secondW;
        }
        m_splitter->setSizes(sizes);
    }
    if (!rightPlace && m_panStack)
        m_panStack->refreshAfterLayoutShift();
}

void MainWindow::updateDualTitleBar()
{
    if (!m_titleBar)
        return;
    m_titleBar->setAppletDualState(dualPanelsAllowed(), m_dualPanelsActive);
    bool floating = false, dockedLeft = false, visible = false;
    appletPanelState(&floating, &dockedLeft, &visible);
    if (!floating)
        m_titleBar->setAppletDockState(visible, dockedLeft);
}

void MainWindow::setAppletPanelVisible(bool visible)
{
    if (!m_appletPanel) return;

    // AppletPanel::setFixedWidth(260) means Qt restores the same width on
    // un-hide automatically — the splitter just shrinks PanStack (stretch=1)
    // by 260 and gives the slot back to the applet.
    const bool changed = m_appletPanel->isVisible() != visible;
    m_appletPanel->setVisible(visible);

    // The panadapter gains or loses the panel's 260 px here, which is the same
    // geometry change that strands its native surface on a dock flip — so the
    // refresh belongs here too, where the width actually changes, rather than
    // being fired blanket from setAppletPanelDockedLeft() on transitions that
    // move nothing.  Guarded on a real change so a redundant setVisible() is
    // still free.
    if (changed) {
        if (m_panStack)
            m_panStack->refreshAfterLayoutShift();
        if (m_splitter)
            m_splitter->update();
    }

    AppSettings::instance().setValue("AppletPanelVisible", visible ? "True" : "False");
    AppSettings::instance().save();
    if (m_titleBar) {
        const bool dockedLeft = AppSettings::instance()
            .value("AppletPanelDockedLeft", "False").toString() == "True";
        m_titleBar->setAppletDockState(visible, dockedLeft);
    }
}

void MainWindow::toggleDetachedAppletPanel()
{
    if (!m_appletPanel)
        return;
    bool floating = false, dockedLeft = false, visible = false;
    appletPanelState(&floating, &dockedLeft, &visible);
    // ANAN fork build 1209 (operator, 29.12, a user: "after the hotkey hides
    // the applet panel, the main window loses the focus"). Hidden, the
    // detached window is torn down -- when it was the active one, Windows
    // hands the activation to whatever window is next (another program);
    // shown, the new window takes it from the main window. Either way the
    // keyboard is no longer the main window's. When the key was pressed in
    // the main window or in the detached panel, the main window is made
    // active again afterwards and its focused widget gets the focus back.
    QWidget* const activeBefore = QApplication::activeWindow();
    const bool giveBack = activeBefore == this
        || (m_appletPanelFloatWindow && activeBefore == m_appletPanelFloatWindow);
    const QPointer<QWidget> focusBefore =
        activeBefore == this ? QApplication::focusWidget() : nullptr;
    if (floating) {
        // As the window's X (build 1047): back to its wall, hidden.
        qInfo() << "Applet panel shortcut: detached panel hidden";
        // ANAN fork build 1212 (operator, 29.12: "the focus still goes away
        // after the panel is hidden"). Build 1209 gave the activation back
        // 50 ms after the detached window was torn down -- by then Windows
        // had already handed it to another program, and Windows does not
        // let a program in the background take the foreground: the main
        // window only flashed on the taskbar. The main window is now made
        // active FIRST, while this program still owns the foreground, and
        // the detached window is hidden after that, no longer active, so
        // Windows has nothing to hand over.
        if (giveBack && m_appletPanelFloatWindow
            && activeBefore == m_appletPanelFloatWindow && !isMinimized() && isVisible()) {
            raise();
            activateWindow();
            rememberAppletPanelFloatRect();   // build 1213: before it is hidden
            m_appletPanelFloatWindow->hide();
        }
        applyAppletPanelState(/*floating=*/false, dockedLeft, /*visible=*/false);
    } else {
        // Detached again, at its saved place and size.
        qInfo() << "Applet panel shortcut: detached panel shown";
        // Build 1212: shown without taking the activation (see above).
        m_appletPanelFloatShowQuiet = giveBack;
        applyAppletPanelState(/*floating=*/true, dockedLeft, /*visible=*/true);
        m_appletPanelFloatShowQuiet = false;
    }
    if (giveBack) {
        // After the window system has done its own activation of the shown
        // window (or of the next one, for the hidden), not before it.
        QTimer::singleShot(50, this, [this, focusBefore] {
            if (isMinimized() || !isVisible())
                return;
            raise();
            activateWindow();
            if (focusBefore && focusBefore->isVisible() && focusBefore->window() == this)
                focusBefore->setFocus(Qt::ActiveWindowFocusReason);
            QWidget* const nowActive = QApplication::activeWindow();
            qInfo().noquote() << "Applet panel shortcut: the main window active again --"
                              << (nowActive == this ? QStringLiteral("active")
                                  : nowActive ? QStringLiteral("NOT active, active is ")
                                                    + nowActive->windowTitle()
                                              : QStringLiteral("NOT active, no window of ours is"));
        });
    }
}

void MainWindow::toggleAppletPanelFloating(bool floating)
{
    if (floating) floatAppletPanel();
    else          dockAppletPanel();
    AppSettings::instance().setValue(
        "AppletPanelFloating", floating ? "True" : "False");
    AppSettings::instance().save();
    if (m_titleBar) {
        m_titleBar->setAppletFloating(floating);
        // While floating, the panel lives in its own window — neither
        // dock-side icon should remain illuminated.  When re-docking,
        // dockAppletPanel restores the persisted side and re-syncs the
        // dock-side icon via setAppletPanelDockedLeft.
        if (floating) {
            const bool dockedLeft = AppSettings::instance()
                .value("AppletPanelDockedLeft", "False").toString() == "True";
            m_titleBar->setAppletDockState(false, dockedLeft);
        }
    }
}

void MainWindow::appletPanelState(bool* floating, bool* dockedLeft,
                                  bool* visible) const
{
    // Floating and visibility come off the widgets — the settings store lags
    // by a save and cannot be trusted mid-transition.  The dock side has no
    // widget to read while the panel is floating (it is out of the splitter),
    // so that one field falls back to the persisted wall it will return to.
    if (floating)
        *floating = m_appletPanelFloatWindow != nullptr;
    if (visible)
        *visible = m_appletPanel && m_appletPanel->isVisible();
    if (dockedLeft) {
        *dockedLeft = AppSettings::instance()
            .value("AppletPanelDockedLeft", "False").toString() == "True";
        if (!m_appletPanelFloatWindow && m_splitter && m_appletPanel) {
            const int appletIdx = m_splitter->indexOf(m_appletPanel);
            const int panIdx    = m_splitter->indexOf(centralPanWidget());
            if (appletIdx >= 0 && panIdx >= 0)
                *dockedLeft = appletIdx < panIdx;
        }
    }
}

void MainWindow::applyAppletPanelState(bool floating, bool dockedLeft, bool visible)
{
    if (!m_appletPanel)
        return;

    // A floating panel is always shown.  Hiding one leaves an empty float
    // window with no affordance to bring the contents back, which is the
    // "white space" state — so this combination is not representable.
    if (floating)
        visible = true;

    // Build 894: two panels are never floating -- popping out (the menu,
    // Ctrl+Shift+S, the bridge) goes back to one panel first.
    if (floating && m_dualPanelsActive)
        setDualPanels(false);

    if (floating) {
        // Record the wall to return to without moving the panel while it
        // lives in its own window; dockAppletPanel() reads this back.
        AppSettings::instance().setValue("AppletPanelDockedLeft",
                                         dockedLeft ? "True" : "False");
        AppSettings::instance().save();
        setAppletPanelVisible(true);
        if (!m_appletPanelFloatWindow)
            toggleAppletPanelFloating(true);
    } else {
        // Tear the float window down first so the panel is back in the
        // splitter before the side and visibility are applied to it.
        if (m_appletPanelFloatWindow)
            toggleAppletPanelFloating(false);
        // QSplitter will not re-slot a HIDDEN child: calling
        // setAppletPanelDockedLeft() while the panel is hidden persists the
        // new side but leaves the widget in its old slot, so it reappears on
        // the wrong wall when shown.  Show it first whenever the wall has to
        // change, then apply the caller's final visibility.
        bool currentLeft = false;
        appletPanelState(nullptr, &currentLeft, nullptr);
        if (currentLeft != dockedLeft && !m_appletPanel->isVisible())
            setAppletPanelVisible(true);
        setAppletPanelDockedLeft(dockedLeft);
        setAppletPanelVisible(visible);
    }
}

void MainWindow::trackPersistentDialog(PersistentDialog* dialog)
{
    if (!dialog) {
        return;
    }
    m_persistentDialogs.removeIf([dialog](const QPointer<PersistentDialog>& tracked) {
        return tracked.isNull() || tracked.data() == dialog;
    });
    m_persistentDialogs.append(QPointer<PersistentDialog>(dialog));
}

void MainWindow::setFramelessWindow(bool on)
{
    auto& s = AppSettings::instance();
    s.setValue("FramelessWindow", on ? "True" : "False");
    s.save();

    // setWindowFlags() re-creates the native window — save and restore
    // geometry so the window stays where the user put it.
    const QRect geom = geometry();
    const bool wasVisible = isVisible();
#ifdef Q_OS_WIN
    // On one side of this switch geometry() is off by Qt's expanded-frame
    // margin error; keep the client area Windows reports instead.
    const QRect nativeClient = wasVisible
            && !(windowState() & (Qt::WindowMinimized | Qt::WindowMaximized | Qt::WindowFullScreen))
        ? nativeClientRect() : QRect();
#endif
    WindowChrome::configure(this, on);
    setGeometry(geom);
    if (wasVisible) {
        show();
    }
#ifdef Q_OS_WIN
    if (nativeClient.isValid()) {
        setNativeClientRect(nativeClient);
    }
#endif

    // Keep the bottom-right size grip in sync — only useful when frameless.
    if (m_sizeGrip) m_sizeGrip->setVisible(on);

    // Propagate to all currently-floating child windows so they match.
    if (m_panStack) m_panStack->setFramelessMode(on);
    if (m_appletPanel && m_appletPanel->containerManager())
        m_appletPanel->containerManager()->setFramelessMode(on);
    if (m_titleBar)
        m_titleBar->setChildDialogsFramelessMode(on);
    // RadioSetupDialog frameless propagation flows through the
    // m_persistentDialogs loop below (#2781) — all four entry points use
    // showOrRaisePersistent so the dialog is always tracked there.
    if (m_reconnectDlg && m_reconnectDlg->findChild<QWidget*>("framelessWindowTitleBar")) {
        setDialogFramelessMode(m_reconnectDlg, on);
    }
    // Propagate to every PersistentDialog-derived dialog created via
    // showOrRaisePersistent().  QPointer entries auto-null on dialog close
    // (WA_DeleteOnClose); prune those as we go so the list doesn't grow
    // monotonically.
    for (auto it = m_persistentDialogs.begin(); it != m_persistentDialogs.end(); ) {
        if (PersistentDialog* dlg = it->data()) {
            dlg->setFramelessMode(on);
            ++it;
        } else {
            it = m_persistentDialogs.erase(it);
        }
    }
    setEditorFramelessMode(m_clientEqEditor, on);
    setEditorFramelessMode(m_clientCompEditor, on);
    setEditorFramelessMode(m_clientGateEditor, on);
    setEditorFramelessMode(m_clientTubeEditor, on);
    setEditorFramelessMode(m_clientPuduEditor, on);
    for (auto* widget : QApplication::topLevelWidgets()) {
        if (widget && widget->objectName() == "quindarToneEditor") {
            setDialogFramelessMode(qobject_cast<QDialog*>(widget), on);
        }
    }
}

void MainWindow::toggleAetherialStrip()
{
    // All entry points (Tools and the CHAIN edit gesture) arrive here. Check
    // the connected radio's TX audio route when opening, but always allow an
    // already-open strip to close.
    if (!windowIsShowing(m_aetherialStrip) && showTxAudioPathErrorIfBlocked()) return;
    if (!m_aetherialStrip) {
        m_aetherialStrip = new AetherialAudioStrip(m_audio, this);
        // Seed the embedded EQ with the current TX filter cutoff values
        // so the dashed yellow guide lines render immediately rather than
        // waiting for the next txFilterCutoffChanged signal.
        const auto& tx = m_radioModel.transmitModel();
        m_aetherialStrip->setTxFilterCutoffs(tx.txFilterLow(), tx.txFilterHigh());
        // Drag-to-adjust on the strip's EQ cutoff lines → same handler
        // the floating ClientEqEditor uses, so dragging in the strip
        // writes the same TX filter command to the radio.
        connect(m_aetherialStrip, &AetherialAudioStrip::cutoffsDragRequested,
                this, &MainWindow::onEqCutoffsDragRequested);
        // Stage bypass via the strip's chain tiles → same handler the
        // docked Chain applet's signal connects to, so both chain
        // widgets repaint and the matching applet refreshes.
        connect(m_aetherialStrip, &AetherialAudioStrip::stageEnabledChanged,
                this, &MainWindow::onTxChainStageEnabledChanged);

        // PUDU monitor record / play — same toggle logic as the docked
        // ClientChainApplet.
        connect(m_aetherialStrip, &AetherialAudioStrip::monitorRecordClicked,
                this, [this]() {
            if (m_finalMonitor->isRecording()) {
                m_finalMonitor->stopRecording();
            } else {
                if (m_finalMonitor->isPlaying()) m_finalMonitor->stopPlayback();
                m_finalMonitor->startRecording();
            }
        });
        connect(m_aetherialStrip, &AetherialAudioStrip::monitorPlayClicked,
                this, [this]() {
            if (m_finalMonitor->isPlaying()) m_finalMonitor->stopPlayback();
            else                            m_finalMonitor->startPlayback();
        });
        // Seed the strip with the monitor's current state.
        m_aetherialStrip->setMonitorRecording(m_finalMonitor->isRecording());
        m_aetherialStrip->setMonitorPlaying(m_finalMonitor->isPlaying());
        m_aetherialStrip->setMonitorHasRecording(m_finalMonitor->hasRecording());
        // Seed the chain's MIC-ready + TX-active indicators (reuse the
        // tx alias declared above for the EQ cutoff seeding).
        const bool ready = (tx.micSelection() == "PC") && !tx.daxOn();
        m_aetherialStrip->setMicInputReady(ready);
        m_aetherialStrip->setTxActive(ready && tx.isTransmitting());
        updateTxAudioPathNotice();
    }
    // windowIsShowing() rather than isVisible(): a minimized strip still
    // reports isVisible(), so the bare check sent it down the hide() branch and
    // the next press called show(), which restores it straight back to
    // minimized.  The strip could then only be recovered from the taskbar/Dock,
    // never from its own button.
    if (windowIsShowing(m_aetherialStrip)) {
        m_aetherialStrip->hide();
    } else {
        showAndRaiseWindow(m_aetherialStrip);
    }
}

void MainWindow::toggleMinimalModeFromAction()
{
    toggleMinimalMode(!m_minimalMode);
    if (m_minimalModeAction) {
        QSignalBlocker blocker(m_minimalModeAction);
        m_minimalModeAction->setChecked(m_minimalMode);
    }
}

void MainWindow::toggleMinimalMode(bool on)
{
    // Canvas mode owns the shell; minimal mode owns the window — they
    // cannot overlap.  Entering minimal from canvas used to reparent an
    // EMPTY applet panel (every applet lent to the canvas, every pan on
    // it, inside the splitter minimal is about to hide): a 260 px window
    // of nothing (8600 field report).  Exit canvas first — synchronously,
    // inside the same user action, so the operator sees one motion, not
    // two — and remember to bring it back on the way out.
    if (on && m_workspaceController && m_workspaceController->isEnabled()) {
        m_canvasWasOnBeforeMinimal = true;
        toggleWorkspaceCanvas(false, /*preserveEnabledPreference=*/true);
    }

    m_minimalMode = on;
    auto& s = AppSettings::instance();

    // ANAN fork build 464 (operator, 16.11, with a screenshot of how it should
    // look): minimal mode is the panadapters alone in a small window. The
    // applet panel goes away (docked or floating), the VFO flags collapse to
    // their badges, the window shrinks to its smallest size; the title bar and
    // the status bar stay. Upstream's minimal mode (a 260 px window of the
    // applet panel alone, no menu, no panadapters) is gone. Nothing of this is
    // persisted as the operator's own choice: the panel's visibility and each
    // flag's collapsed state come back as they were.
    if (on) {
        m_enteringMinimalMode = true;

        // The full-mode window, to come back to (Maximized / FullScreen kept).
        s.setValue("FullModeGeometry", saveGeometry().toBase64());
#ifdef Q_OS_WIN
        saveNativeClientRect(QStringLiteral("fullMode"));
#endif
        if (windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen))
            showNormal();

        // The applet panel: hidden, not through setAppletPanelVisible() (that
        // would persist it as the operator's choice).
        m_minimalHidAppletPanel = false;
        m_minimalHidAppletFloat = false;
        if (m_appletPanelFloatWindow && m_appletPanelFloatWindow->isVisible()) {
            m_appletPanelFloatWindow->hide();
            m_minimalHidAppletFloat = true;
        } else if (m_appletPanel && m_appletPanel->isVisible()) {
            m_appletPanel->hide();
            m_minimalHidAppletPanel = true;
            if (m_panStack)
                m_panStack->refreshAfterLayoutShift();
        }

        // The VFO flags: collapsed, without touching their saved preference.
        m_minimalCollapsedSlices.clear();
        for (SliceModel* sl : m_radioModel.slices()) {
            if (!sl)
                continue;
            SpectrumWidget* sw = spectrumForSlice(sl);
            VfoWidget* vfo = sw ? sw->vfoWidget(sl->sliceId()) : nullptr;
            if (vfo && !vfo->isCollapsed()) {
                vfo->setCollapsed(true, /*persist=*/false);
                m_minimalCollapsedSlices.insert(sl->sliceId());
            }
        }

        // The window to its smallest size (the layout's minimum), or to the
        // size the operator gave it in minimal mode last time.
        setMinimumSize(0, 0);
        QTimer::singleShot(0, this, [this]() {
            if (m_minimalMode) {
                auto& st = AppSettings::instance();
                const QByteArray geom = QByteArray::fromBase64(
                    st.value("MinimalModeGeometryV2", "").toByteArray());
                if (!geom.isEmpty()) {
                    restoreGeometry(geom);
#ifdef Q_OS_WIN
                    restoreNativeClientRect(QStringLiteral("minimalModeV2"));
#endif
                } else {
                    resize(minimumSizeHint());
                }
            }
            m_enteringMinimalMode = false;
        });

    } else {
        if (m_minimalModeAction) {
            QSignalBlocker b(m_minimalModeAction);
            m_minimalModeAction->setChecked(false);
        }

        // The minimal window, kept for the next time (not a maximized rect).
        const bool abnormalState =
            windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen);
        if (abnormalState) {
            showNormal();
        } else {
            s.setValue("MinimalModeGeometryV2", saveGeometry().toBase64());
#ifdef Q_OS_WIN
            saveNativeClientRect(QStringLiteral("minimalModeV2"));
#endif
        }

        // The flags this mode collapsed, open again.
        for (SliceModel* sl : m_radioModel.slices()) {
            if (!sl || !m_minimalCollapsedSlices.contains(sl->sliceId()))
                continue;
            SpectrumWidget* sw = spectrumForSlice(sl);
            if (VfoWidget* vfo = sw ? sw->vfoWidget(sl->sliceId()) : nullptr)
                vfo->setCollapsed(false, /*persist=*/false);
        }
        m_minimalCollapsedSlices.clear();

        // The applet panel back where it was.
        if (m_minimalHidAppletFloat && m_appletPanelFloatWindow) {
            m_appletPanelFloatWindow->show();
        } else if (m_minimalHidAppletPanel && m_appletPanel) {
            m_appletPanel->show();
            if (m_panStack)
                m_panStack->refreshAfterLayoutShift();
        }
        m_minimalHidAppletPanel = false;
        m_minimalHidAppletFloat = false;

        // The full-mode minimum and window.
        setMinimumSize(1024, 400);
        m_titleBar->setMinimalMode(false);
        statusBar()->show();
        updateStatusBarMinimumWidth();
        const QByteArray geom = QByteArray::fromBase64(
            s.value("FullModeGeometry", "").toByteArray());
        if (!geom.isEmpty())
            restoreGeometry(geom);
#ifdef Q_OS_WIN
        if (!geom.isEmpty() && !(windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen)))
            restoreNativeClientRect(QStringLiteral("fullMode"));
#endif

        // Minimal entered from canvas mode returns to canvas mode (deferred
        // one turn, as upstream).
        if (m_canvasWasOnBeforeMinimal) {
            QTimer::singleShot(0, this, [this] {
                if (m_minimalMode || !m_workspaceController)
                    return;
                if (m_workspaceController->isEnabled()) {
                    m_canvasWasOnBeforeMinimal = false;
                    return;
                }
                toggleWorkspaceCanvas(true);
            });
        }
    }

    // Build 465: the title bar's arrow points the way out of the mode.
    if (m_titleBar)
        m_titleBar->setMinimalIndicator(on);

    s.setValue("MinimalModeEnabled", on ? "True" : "False");
    s.save();
}

SpectrumWidget* MainWindow::spectrumForSlice(SliceModel* s) const
{
    if (s && m_panStack) {
        auto* sw = m_panStack->spectrum(s->panId());
        if (sw) return sw;
    }
    return spectrum();  // fallback to active pan
}

void MainWindow::showPanadapterInterlockNotification(const QString& message,
                                                     const QString& key,
                                                     const QString& panId)
{
    if (!panId.trimmed().isEmpty() && m_panStack) {
        if (SpectrumWidget* sw = m_panStack->spectrum(panId.trimmed())) {
            sw->showInterlockNotification(message, key, 5000);
            return;
        }
    }

    SliceModel* target = nullptr;
    for (auto* s : m_radioModel.slices()) {
        if (s && s->isTxSlice()) {
            target = s;
            break;
        }
    }
    if (!target)
        target = activeSlice();

    if (auto* sw = spectrumForSlice(target))
        sw->showInterlockNotification(message, key, 5000);
}

// ─── Pan layout application ───────────────────────────────────────────────────

// ─── Keyboard Shortcuts ───────────────────────────────────────────────────────

// Single owner of the Tools menu enable/visible/tooltip state. Called from
// QMenu::aboutToShow and from applyCapabilitiesToUi(), because the automation
// bridge invokes actions in a closed menu bar and checks only isEnabled().
void MainWindow::updateToolsMenuState()
{
    const bool connected = m_radioModel.isConnected();
    const RadioCapabilities caps = m_radioModel.backendCapabilities();
    const auto& tx = m_radioModel.transmitModel();
    const auto& tuner = m_radioModel.tunerModel();
    const bool idle = !tx.isTuning() && !tx.isMox() && !tx.isTransmitting();
    const bool txReady = connected && caps.canTransmit
        && m_radioModel.txOwnedByUs() && idle;
    const bool hasTxApplet = m_appletPanel && m_appletPanel->txApplet();

    // An external TunerGenius XL in OPERATE puts the internal ATU out of the
    // line, and TxApplet::updateAtuAvailability() greys the ATU and MEM buttons
    // for exactly that reason (#443). The ATU right-click menu rides the
    // disabled ATU button, so before Tools existed that gate was also the only
    // route to these two actions — lifting them to the menu bar without the same
    // condition would make Tools the one way left to pre-tune through a tuner
    // that is in OPERATE.
    const bool tgxlOperate = tuner.isPresent() && tuner.isOperate()
        && !tuner.isBypass();
    const bool memories = caps.hasTunerMemories && !tgxlOperate;

    if (m_addPanAction) {
        m_addPanAction->setEnabled(connected && m_panStack
            && m_panStack->count() < m_radioModel.maxPanadapters());
    }
    if (m_aetherialAction) {
        m_aetherialAction->setChecked(m_aetherialStrip
            && m_aetherialStrip->isVisible());
    }
    if (m_cwKeyerAction) {
        m_cwKeyerAction->setVisible(!connected || caps.hasRadioSideCwKeyer);
        m_cwKeyerAction->setEnabled(m_cwxIndicator && m_cwxIndicator->isEnabled());
        m_cwKeyerAction->setChecked(m_cwxPanel && m_cwxPanel->isVisible());
    }
#ifdef AETHER_ASR_ENABLED
    if (m_copyAssistAction) {
        const bool copyVisible = m_copyAssistApplet
            && m_copyAssistApplet->isCopyAssistVisible();
        m_copyAssistAction->setEnabled(
            m_asrIndicator && (m_asrIndicator->isEnabled() || copyVisible));
        m_copyAssistAction->setChecked(copyVisible);
    }
#endif


    // Every disabling condition names itself. A greyed control with no stated
    // reason reads as broken (#5510), and Pre-tune now has five of them.
    if (m_preTuneAction) {
        m_preTuneAction->setEnabled(txReady && memories && tx.memoriesEnabled()
            && hasTxApplet);
        const QString reason =
            !caps.hasTunerMemories
                ? tr("ATU memory controls are unavailable for this radio")
            : tgxlOperate
                ? tr("Disabled — TGXL is in OPERATE mode")
            : !hasTxApplet
                ? tr("The transmit applet is unavailable in this build")
            : !tx.memoriesEnabled()
                ? tr("Enable MEM before running the pre-tune sweep")
            : !txReady
                ? tr("Requires an idle, TX-capable radio with this client "
                     "holding the interlock")
            : QString();
        m_preTuneAction->setToolTip(reason);
        m_preTuneAction->setStatusTip(reason);
    }
    if (m_clearAtuAction) {
        m_clearAtuAction->setEnabled(connected && memories && hasTxApplet);
        const QString reason =
            !caps.hasTunerMemories
                ? tr("ATU memory controls are unavailable for this radio")
            : tgxlOperate
                ? tr("Disabled — TGXL is in OPERATE mode")
            : !hasTxApplet
                ? tr("The transmit applet is unavailable in this build")
            : !connected
                ? tr("Connect to a radio first")
            : QString();
        m_clearAtuAction->setToolTip(reason);
        m_clearAtuAction->setStatusTip(reason);
    }

    if (m_gpsDashboardAction) {
        m_gpsDashboardAction->setVisible(!connected
            || (caps.hasGpsLocation && m_radioModel.hasGpsHardware()));
    }

    if (m_agcTCalibrationMenuAction) {
        SliceModel* active = activeSlice();
        const bool externalRx = active
            && active->externalReceiveReplacementActive();
        m_agcTCalibrationMenuAction->setEnabled(connected && active && !externalRx);
        const QString reason =
            !connected
                ? tr("Connect to a radio first")
            : !active
                ? tr("No active receiver to calibrate")
            : externalRx
                ? tr("Not available while an external receive source "
                     "replaces this slice's RX")
            : QString();
        m_agcTCalibrationMenuAction->setToolTip(reason);
        m_agcTCalibrationMenuAction->setStatusTip(reason);
    }
}

void MainWindow::updateKeyerAvailability()
{
    static const QString kActive   = "QLabel { color: #00b4d8; font-weight: bold; font-size: 24px; }";
    static const QString kAvail    = "QLabel { color: #404858; font-weight: bold; font-size: 24px; }";
    static const QString kDisabled = "QLabel { color: #252530; font-weight: bold; font-size: 24px; }";

    // QWidget::setStyleSheet() does not compare before it acts — it unpolishes
    // and repolishes the widget every call. This function is no longer reached
    // only on mode and connection edges: applyCapabilitiesToUi() calls it, and
    // that slot is itself re-invoked from the gpsStatusChanged lambda, which a
    // GPSDO Flex drives periodically because the status carries UTC time. Three
    // labels restyled per second for no change is cheap but pointless, so the
    // rewrite is skipped when the sheet already matches.
    const auto setIndicatorStyle = [](QLabel* label, const QString& sheet) {
        if (label && label->styleSheet() != sheet) {
            label->setStyleSheet(sheet);
        }
    };

    // CWX and DVK both key the radio's TX slice, so their availability and
    // F1-F12 shortcuts follow that slice — not the selected RX slice.  FlexLib
    // scopes CWX to the TX slice (reference/FlexLib_API_v4.1.5.39794/FlexLib/
    // CWX.cs:186-199 getTXFrequency() returns the IsTransmitSlice's Freq).
    // Driving both keyers from the *same* slice's mode keeps the two F1-F12
    // sets mutually exclusive (CW vs voice can't both be true), so Qt never
    // sees two enabled ApplicationShortcuts per key and won't emit
    // activatedAmbiguously (#2464, #2582, #4173).
    SliceModel* txSlice = m_radioModel.txSlice();
    const QString txMode = txSlice ? txSlice->mode() : QString();
    // Mirror "the TX slice is in a CW mode" into the CW over machinery: the
    // record-gate latch must not arm off a key edge in a voice mode, and
    // leaving CW ends any over in flight (#4281). This function already
    // re-runs on every mode change and TX-slice reassignment — exactly the
    // coverage the mirror needs. No TX slice (receive-only) parses as not-CW.
    if (m_audio) {
        m_audio->setTxModeCw(isCwMode(txMode));
    }
    // Both keyers AND a family capability into the availability that drives
    // enabled state, panel auto-hide and F1-F12 arming: the F-keys are
    // ApplicationShortcuts that stay armed while the hidden button is gone, and
    // would send `cwx send` to a backend without the verb. Read via RadioModel's
    // accessors (shared with FlexControl, MQTT, TCI and the bridge), which apply
    // the permissive disconnected rule; raw caps would read false with no radio.
    const bool hasCwKeyer = m_radioModel.hasRadioSideCwKeyer();
    const bool hasVoiceKeyer = m_radioModel.hasVoiceKeyer();

    const bool txIsCw  = hasCwKeyer
                         && isCwMode(txMode);
    // Voice-mode test through the shared predicate: the ASR block below asks
    // the same question of a DIFFERENT slice, and one list keeps the two from
    // drifting on which modes count (VoiceModeGate.h).
    const bool txIsSsb = isVoiceMode(txMode);

    // DVK carries a second, mode-independent gate: the radio's own DVK
    // entitlement. Unlike the mode gate it survives every mode change, so it is
    // evaluated once here and applied to the indicator, the panel and the
    // F1-F12 shortcuts alike — otherwise the keys stay armed and each keypress
    // is refused by the radio (the "silently does nothing" report).
    // Radio vs Local keyer (RFC #4214) follows the same licence statuses, so
    // re-resolve it here; with Local selected the entitlement stops gating.
    applyVoiceKeyerSource();
    // Local playback is voice audio: if the TX slice leaves a voice mode
    // mid-message, unkey rather than feed speech into CW or data (Principle VI).
    if (m_voiceKeyer && m_voiceKeyer->isTransmitting() && txSlice && !txIsSsb) {
        m_voiceKeyer->abortTransmission(QStringLiteral("The transmit slice left voice mode."));
    }
    const DvkIndicatorBlocker dvkBlocker = voiceKeyerIndicatorBlocker(
        voiceKeyerSource(),
        txIsSsb,
        m_radioModel.licenseFeatureSeen(kDvkLicenseFeature),
        m_radioModel.licenseFeatureEnabled(kDvkLicenseFeature),
        m_radioModel.dvkLicenseRefused());
    // The usable test is ANDed in HERE rather than into the mode test, because
    // isVoiceMode() is shared with the ASR indicator below and Copy Assist is
    // host-side — folding a voice-keyer capability into the shared predicate
    // would take a working transcription feature down with the keyer. Which
    // capability matters depends on the keyer being driven: the radio's own DVK
    // for Radio, merely the ability to transmit for Local.
    const bool dvkAvailable = voiceKeyerUsable(voiceKeyerSource(), hasVoiceKeyer,
                                               m_radioModel.backendCapabilities().canTransmit)
                              && (dvkBlocker == DvkIndicatorBlocker::None);
    const bool dvkUnlicensed = (dvkBlocker == DvkIndicatorBlocker::NotLicensed);

    if (m_cwxPanel) {
        m_cwxPanel->setShortcutsEnabled(txIsCw
                                        && m_radioModel.hasCwTextStoredMacros());
    }
    if (m_dvkPanel) m_dvkPanel->setShortcutsEnabled(dvkAvailable);
    // Build 1109: the RTTY keyboard's F1..F12 / Pause / Esc while the
    // transmitting receiver is in RTTY (never together with CWX's or DVK's:
    // RTTY is neither CW nor voice).
    if (auto* rttyKeyer = qobject_cast<RttyKeyerPanel*>(m_rttyKeyer.data()))
        rttyKeyer->setShortcutsEnabled(txMode == QLatin1String("RTTY") && m_radioModel.isConnected());
    // The local keyer is verified on FlexRadio; on a radio with no voice keyer
    // of its own (Hermes-Lite 2, Icom, ...) it is Beta until those radios have
    // been tested on the air. hasVoiceKeyer() is permissive while disconnected,
    // so the word appears only once such a radio is actually connected.
    if (m_dvkPanel) {
        m_dvkPanel->setSourceQualifier(voiceKeyerSource() == VoiceKeyerSource::Local && !hasVoiceKeyer
                                           ? QStringLiteral("Beta") : QString());
    }

    // Only auto-hide an open panel when a TX slice *exists* and is in the wrong
    // mode (a deliberate mode change).  A momentary "no TX slice" — during a TX
    // handoff between slices, or a band-recall that drops+recreates the TX slice
    // — must not yank an open panel the user can't get back (updateKeyer only
    // hides; showing is user-driven) (#4173).
    m_cwxIndicator->setEnabled(txIsCw);
    if (txSlice && !txIsCw && m_cwxPanel->isVisible()) {
        m_cwxPanel->hide();
        setIndicatorStyle(m_cwxIndicator, kDisabled);
    } else if (m_cwxPanel->isVisible()) {
        setIndicatorStyle(m_cwxIndicator, kActive);
    } else {
        setIndicatorStyle(m_cwxIndicator, txIsCw ? kAvail : kDisabled);
    }
    m_cwxIndicator->setCursor(txIsCw ? Qt::PointingHandCursor : Qt::ArrowCursor);
    StatusIndicator::setCheckedFor(m_cwxIndicator, m_cwxPanel->isVisible());

    // DVK: available in voice modes (SSB, AM, FM — not DIGU/DIGL), and only on
    // a radio that reports the DVK entitlement (see dvkIndicatorBlocker).
    m_dvkIndicator->setEnabled(dvkAvailable);
    // An unlicensed radio said so itself, so hide an open panel whether or not
    // a TX slice currently exists — the mode gate's "keep it open across a
    // transient no-TX-slice" caveat (#4173) applies only to the mode gate.
    if ((dvkUnlicensed || (txSlice && !txIsSsb)) && m_dvkPanel->isVisible()) {
        m_dvkPanel->hide();
        setIndicatorStyle(m_dvkIndicator, kDisabled);
    } else if (m_dvkPanel->isVisible()) {
        setIndicatorStyle(m_dvkIndicator, kActive);
    } else {
        setIndicatorStyle(m_dvkIndicator, dvkAvailable ? kAvail : kDisabled);
    }
    m_dvkIndicator->setCursor(dvkAvailable ? Qt::PointingHandCursor
                                           : Qt::ArrowCursor);
    StatusIndicator::setCheckedFor(m_dvkIndicator, m_dvkPanel->isVisible());
    // An unlicensed radio gets a tooltip naming the missing subscription; the
    // mode gate keeps the normal one, since the panel's own title and the F-key
    // rows already make "wrong mode" obvious once it opens.
    m_dvkIndicator->setToolTip(dvkIndicatorTooltip(dvkBlocker));
    // A tooltip is never announced, so the reason also rides the description.
    m_dvkIndicator->setAccessibleDescription(dvkIndicatorTooltip(dvkBlocker));

#ifdef AETHER_ASR_ENABLED
    // ASR (Copy Assist): available in voice modes only (dimmed in CW and
    // DIGx/RTTY), gated on the SELECTED slice, which the rest of Copy Assist
    // follows (setActiveSliceInternal()) — not the TX slice, which may not exist
    // (#4825). Native independent audio exports follow this selected slice
    // before client DSP and monitor controls. Other radios retain the chosen
    // presentation tap; on Flex that stream mixes audible slices. Hiding the
    // panel stops transcription when the selection leaves voice mode.
    SliceModel* asrSlice = activeSlice();
    const bool asrIsVoice = asrSlice && isVoiceMode(asrSlice->mode());
    if (m_asrIndicator) {
        // Only a slice that EXISTS in the wrong mode closes the panel; this
        // function only hides, showing is user-driven. A null slice is not a mode
        // change: a FLEX band recall drops and recreates the slice (#4158), and
        // disconnect also lands here (the last transcript stays readable). A
        // band recall can also hand over a surviving CW/DIGx slice, so
        // m_bandRecallSelection (BandRecallSelectionGuard.h) suppresses that.
        // Decision lives in VoiceModeGate.h so a test can pin it.
        const bool bandRecallInFlight =
            asrSlice
            && m_bandRecallSelection.isActive(asrSlice->panId(),
                                              QDateTime::currentMSecsSinceEpoch());
        if (shouldAutoHideCopyAssist(
                m_copyAssistApplet && m_copyAssistApplet->isCopyAssistVisible(),
                asrSlice != nullptr,
                asrSlice ? asrSlice->mode() : QString(),
                bandRecallInFlight)) {
            m_copyAssistApplet->setCopyAssistVisible(false);
        }

        // Read visibility AFTER the auto-hide, not before. The enabled state
        // and the cursor both key off it, and computing them from the pre-hide
        // value left the indicator enabled with a pointing hand over a panel
        // that had just been closed: the click passed the isEnabled() guard in
        // MainWindow_Shortcuts.cpp, showCopyAssist() re-opened the panel, and
        // this function closed it again in the same handler — an affordance
        // that promised something and did nothing, until some unrelated
        // refresh happened along (PR #4932 review).
        const bool asrVisible =
            m_copyAssistApplet && m_copyAssistApplet->isCopyAssistVisible();

        // Enabled when the mode allows OPENING it, or whenever the panel is
        // already open so it can always be CLOSED. The second half exists
        // because a disabled QLabel swallows its own clicks
        // (MainWindow_Shortcuts.cpp) and CopyAssistPanel has no close button of
        // its own — without it, any state that leaves the panel open while the
        // gate says no strands a panel the operator cannot dismiss. Fixing that
        // here, in the panel's own affordance, is what lets the auto-hide above
        // keep the conservative shape (PR #4932 review).
        m_asrIndicator->setEnabled(asrIsVoice || asrVisible);
        // An open panel reads kActive whatever the mode says — including the
        // band-recall and disconnect cases the auto-hide deliberately skips,
        // where ASR is genuinely still running.
        setIndicatorStyle(m_asrIndicator,
                          asrVisible ? kActive
                                     : (asrIsVoice ? kAvail : kDisabled));
        StatusIndicator::setCheckedFor(m_asrIndicator, asrVisible);
        // Cursor tracks the ENABLED state, not the mode, so the hand appears on
        // exactly the clicks that do something — including the close-an-open-
        // panel case where the mode gate says no.
        m_asrIndicator->setCursor((asrIsVoice || asrVisible)
                                      ? Qt::PointingHandCursor
                                      : Qt::ArrowCursor);
    }
#endif
    // Commands invoked while Tools is closed must follow the same selection
    // and mode edge as their status indicators.
    updateToolsMenuState();
}

void MainWindow::centerActiveSliceInPanadapter(bool forceRadioCenter, double centerMhz)
{
    auto* s = activeSlice();
    if (!s || s->panId().isEmpty()) return;

    auto* sw = spectrumForSlice(s);
    if (!sw) return;

    auto* pan = m_radioModel.panadapter(s->panId());
    // A kiwi-display pan centers with the WIDGET's live span and no radio
    // write: its radio-side geometry froze at kiwi assignment (#3825/#4081),
    // so the model bandwidth is stale the moment the operator zooms — pairing
    // the new center with it would snap the zoom back — see PanRecenterPolicy.
    const bool kiwiDisplayActive = false;  // KiwiSDR removed (ANAN-100D port)
    const double bandwidthMhz = PanRecenterPolicy::recenterBandwidthMhz(
        kiwiDisplayActive, sw->bandwidthMhz(),
        pan ? pan->bandwidthMhz() : m_radioModel.panBandwidthMhz());
    const double targetMhz = (centerMhz > 0.0) ? centerMhz : s->frequency();
    // Keep the view's low edge >= 0 Hz. The non-kiwi path clamps via
    // requestPanCenter -> applyTuneCenteringWrite, but a kiwi-display pan renders
    // widget-local with no radio echo to correct a negative edge, so a wide span
    // on an LF/VLF/MW slice (0.137 - 0.25 = -0.113 MHz) would draw off-screen.
    // Matches std::max(center, bw/2) in the sibling recenter paths.
    const double viewCenterMhz = std::max(targetMhz, bandwidthMhz / 2.0);

    if (m_panStack) {
        if (auto* applet = m_panStack->panadapter(s->panId()))
            m_panStack->setActivePan(applet->panId());
    }

    // #4142 — ask the radio FIRST, so the local view can only advance if the
    // command actually reached the wire. During a profile load this center write
    // is suppressed; centering the spectrum on a center the radio never took is
    // exactly what projects honest tiles into a lying frame and bakes black rows
    // into waterfall history. requestPanCenter() defers and replays it instead.
    bool centerDeferred = false;
    if (!kiwiDisplayActive && forceRadioCenter && m_radioModel.isConnected()) {
        centerDeferred = !requestSlicePanCenter(m_radioModel, s->sliceId(), targetMhz);
    }

    // Keep the local spectrum centered immediately so the active slice marker is
    // visible before the radio's status echo arrives — unless the center was
    // deferred, in which case the pan must keep showing truthful spectrum for the
    // span the radio still has.
    if (!centerDeferred) {
        sw->setFrequencyRange(viewCenterMhz, bandwidthMhz);
    }
    pushSliceFrequencyToOverlays(s, targetMhz);

    TuneCenteringResult result;
    result.oldCenterMhz = pan ? pan->centerMhz() : targetMhz;
    result.newCenterMhz = targetMhz;
    result.bandwidthMhz = bandwidthMhz;
    result.followRevealTriggered = true;
    result.hardCenterUsed = true;
    logTunePolicyDecision("center-active-slice", TuneIntent::AbsoluteJump,
                          s->frequency(), s->frequency(), result);
}

// registerShortcutActions() lives in MainWindow_Shortcuts.cpp (#3351 Phase 1c).
void MainWindow::showNr2ParamPopup(const QPoint& globalPos)
{
    auto* popup = new DspParamPopup(this);
    Nr2SettingsModel& model = Nr2SettingsModel::instance();
    const Nr2SettingsModel::Config initial = model.config();
    const bool thresholdAvailable = initial.gainMethod == 0
        || initial.gainMethod == 2;

    const DspParamPopup::SliderControl reduction = popup->addSlider(
        "Reduction", 50, 200,
        static_cast<int>(std::lround(initial.gainMax * 100.0f)),
        [](int v) { return QString::number(v / 100.0f, 'f', 2); },
        [this](int v) {
            const float val = v / 100.0f;
            Nr2SettingsModel::instance().setGainMax(val);
            QMetaObject::invokeMethod(m_audio, [this, val]() { m_audio->setNr2GainMax(val); });
        });

    const DspParamPopup::SliderControl naturalness = popup->addSlider(
        "Naturalness", 0, 15,
        static_cast<int>(std::lround(initial.gainFloor * 100.0f)),
        [](int v) { return QString::number(v / 100.0f, 'f', 2); },
        [this](int v) {
            const float val = v / 100.0f;
            Nr2SettingsModel::instance().setGainFloor(val);
            QMetaObject::invokeMethod(m_audio, [this, val]() {
                m_audio->setNr2GainFloor(val);
            });
        });

    const DspParamPopup::SliderControl smoothing = popup->addSlider(
        "Smoothing", 50, 98,
        static_cast<int>(std::lround(initial.gainSmooth * 100.0f)),
        [](int v) { return QString::number(v / 100.0f, 'f', 2); },
        [this](int v) {
            const float val = v / 100.0f;
            Nr2SettingsModel::instance().setGainSmooth(val);
            QMetaObject::invokeMethod(m_audio, [this, val]() { m_audio->setNr2GainSmooth(val); });
        });

    DspParamPopup::SliderControl threshold = popup->addSlider(
        "Voice Threshold", 5, 50,
        static_cast<int>(std::lround(initial.qspp * 100.0f)),
        [](int v) { return QString::number(v / 100.0f, 'f', 2); },
        [this](int v) {
            const float val = v / 100.0f;
            Nr2SettingsModel::instance().setQspp(val);
            QMetaObject::invokeMethod(m_audio, [this, val]() { m_audio->setNr2Qspp(val); });
        },
        thresholdAvailable,
        thresholdAvailable
            ? QStringLiteral("Speech-presence threshold used by this gain method.")
            : QStringLiteral(
                "Voice Threshold does not affect the selected gain method."));

    // ANAN fork build 587: on an ANAN NR2 is WDSP's EMNR in the receiver, as
    // in Thetis -- these four AetherSDR-only controls do not reach it.
    // Build 589: always (ANAN radios only).
    const bool wdspNr2 = true;
    if (wdspNr2) {
        const QString why = QStringLiteral(
            "ANAN: NR2 runs in the receiver as in Thetis; this control is not used.");
        for (const DspParamPopup::SliderControl& c : {reduction, naturalness, smoothing, threshold}) {
            c.setEnabled(false);
            c.setToolTip(why);
        }
    }

    QCheckBox* aeFilter = popup->addCheckbox("AE Filter", initial.aeFilter,
        [this](bool on) {
            Nr2SettingsModel::instance().setAeFilter(on);
            QMetaObject::invokeMethod(m_audio, [this, on]() { m_audio->setNr2AeFilter(on); });
        });

    connect(&model, &Nr2SettingsModel::configChanged, popup,
            [reduction, naturalness, smoothing, threshold, aeFilter, wdspNr2]() {
        const Nr2SettingsModel::Config config =
            Nr2SettingsModel::instance().config();
        reduction.slider->setValue(static_cast<int>(
            std::lround(config.gainMax * 100.0f)));
        naturalness.slider->setValue(static_cast<int>(
            std::lround(config.gainFloor * 100.0f)));
        smoothing.slider->setValue(static_cast<int>(
            std::lround(config.gainSmooth * 100.0f)));
        threshold.slider->setValue(static_cast<int>(
            std::lround(config.qspp * 100.0f)));
        aeFilter->setChecked(config.aeFilter);

        const bool available = config.gainMethod == 0
            || config.gainMethod == 2;
        if (wdspNr2)   // build 587
            return;
        threshold.setEnabled(available);
        threshold.setToolTip(available
            ? QStringLiteral(
                "Speech-presence threshold used by this gain method.")
            : QStringLiteral(
                "Voice Threshold does not affect the selected gain method."));
    });

    popup->finalize(
        [this]() { ensureAetherRxDialog(); },
        nullptr  // Reset handled by individual control resetters
    );

    popup->showAt(globalPos);
}

void MainWindow::showNr4ParamPopup(const QPoint& globalPos)
{
    auto& s = AppSettings::instance();
    auto* popup = new DspParamPopup(this);

    popup->addSlider("Reduction (dB)", 0, 400,
        static_cast<int>(s.value("NR4ReductionAmount", "10.0").toFloat() * 10),
        [](int v) { return QString::number(v / 10.0f, 'f', 1); },
        [this](int v) {
            float val = v / 10.0f;
            auto& s = AppSettings::instance();
            s.setValue("NR4ReductionAmount", QString::number(val, 'f', 1));
            s.save();
            QMetaObject::invokeMethod(m_audio, [this, val]() { m_audio->setNr4ReductionAmount(val); });
        });

    popup->addSlider("Smoothing (%)", 0, 100,
        static_cast<int>(s.value("NR4SmoothingFactor", "0.0").toFloat()),
        [](int v) { return QString::number(v); },
        [this](int v) {
            auto& s = AppSettings::instance();
            s.setValue("NR4SmoothingFactor", QString::number(static_cast<float>(v), 'f', 1));
            s.save();
            QMetaObject::invokeMethod(m_audio, [this, v]() { m_audio->setNr4SmoothingFactor(static_cast<float>(v)); });
        });

    popup->addSlider("Masking Depth", 0, 100,
        static_cast<int>(s.value("NR4MaskingDepth", "0.50").toFloat() * 100),
        [](int v) { return QString::number(v / 100.0f, 'f', 2); },
        [this](int v) {
            float val = v / 100.0f;
            auto& s = AppSettings::instance();
            s.setValue("NR4MaskingDepth", QString::number(val, 'f', 2));
            s.save();
            QMetaObject::invokeMethod(m_audio, [this, val]() { m_audio->setNr4MaskingDepth(val); });
        });

    popup->addSlider("Suppression", 0, 100,
        static_cast<int>(s.value("NR4SuppressionStrength", "0.50").toFloat() * 100),
        [](int v) { return QString::number(v / 100.0f, 'f', 2); },
        [this](int v) {
            float val = v / 100.0f;
            auto& s = AppSettings::instance();
            s.setValue("NR4SuppressionStrength", QString::number(val, 'f', 2));
            s.save();
            QMetaObject::invokeMethod(m_audio, [this, val]() { m_audio->setNr4SuppressionStrength(val); });
        });

    popup->addCheckbox("Adaptive Noise",
        s.value("NR4AdaptiveNoise", "True").toString() == "True",
        [this](bool on) {
            auto& s = AppSettings::instance();
            s.setValue("NR4AdaptiveNoise", on ? "True" : "False");
            s.save();
            QMetaObject::invokeMethod(m_audio, [this, on]() { m_audio->setNr4AdaptiveNoise(on); });
        });

    popup->finalize(
        [this]() { ensureAetherRxDialog(); },
        nullptr  // Reset handled by individual control resetters
    );

    popup->showAt(globalPos);
}

void MainWindow::showDfnrParamPopup(const QPoint& globalPos)
{
    auto& s = AppSettings::instance();
    auto* popup = new DspParamPopup(this);

    popup->addSlider("Attenuation Limit (dB)", 0, 100,
        static_cast<int>(s.value("DfnrAttenLimit", "100").toFloat()),
        [](int v) { return QString::number(v); },
        [this](int v) {
            float db = static_cast<float>(v);
            auto& s = AppSettings::instance();
            s.setValue("DfnrAttenLimit", QString::number(db, 'f', 0));
            s.save();
            QMetaObject::invokeMethod(m_audio, [this, db]() { m_audio->setDfnrAttenLimit(db); });
        });

    popup->addSlider("Post-Filter Beta", 0, 30,
        static_cast<int>(s.value("DfnrPostFilterBeta", "0.0").toFloat() * 100),
        [](int v) { return QString::number(v / 100.0f, 'f', 2); },
        [this](int v) {
            float beta = v / 100.0f;
            auto& s = AppSettings::instance();
            s.setValue("DfnrPostFilterBeta", QString::number(beta, 'f', 2));
            s.save();
            QMetaObject::invokeMethod(m_audio, [this, beta]() { m_audio->setDfnrPostFilterBeta(beta); });
        });

    popup->finalize(
        [this]() { ensureAetherRxDialog(); },
        nullptr
    );

    popup->showAt(globalPos);
}

void MainWindow::showMnrSettings()
{
    if (auto* dlg = ensureAetherRxDialog()) {
        dlg->selectTab("MNR");
    }
}

void MainWindow::applyPanLayout(const QString& layoutId)
{
    if (!m_radioModel.isConnected()) return;
    ++m_panLayoutRequestGeneration;

    const int needed = panCountForLayoutId(layoutId);
    const bool canvasLayout = m_workspaceController
        && m_workspaceController->isEnabled();
    const QStringList canvasPanIds = canvasLayout
        ? m_workspaceController->activeMainPanIdsForLayout() : QStringList{};
    const int existing = canvasLayout ? canvasPanIds.size() : m_panStack->count();
    if (!canvasLayout) {
        ++m_canvasPanLayoutGeneration;
        m_pendingCanvasPanLayoutId.clear();
        m_pendingCanvasPanLayoutTarget = -1;
    }

    if (needed < existing) {
        qDebug() << "applyPanLayout: reducing from" << existing << "to" << needed << "pans";

        // Close extra pans from the end (keep the first N)
        QStringList removalCandidates;
        if (canvasLayout) {
            removalCandidates = canvasPanIds;
        } else {
            for (PanadapterApplet* applet : m_panStack->allApplets()) {
                removalCandidates.append(applet->panId());
            }
        }
        int toRemove = existing - needed;
        for (int i = removalCandidates.size() - 1; i >= 0 && toRemove > 0; --i) {
            const QString panId = removalCandidates.at(i);
            if (panId == PanSliceTitle::kPlaceholderPanId) continue;
            if (ananBaseReceiverPan(panId)) continue;   // build 511: receiver A stays
            qDebug() << "applyPanLayout: closing pan" << panId;
            // Route through removePanadapter so a layout-shrink tears down the
            // waterfall too ("display pan remove" + "display panafall remove"),
            // not just the panadapter stream. (#3843)
            m_radioModel.removePanadapter(panId);
            // Radio will send "removed" status → panadapterRemoved signal
            // → PanadapterStack::removePanadapter()
            --toRemove;
        }

        // Pan removal and slot rekeying arrive asynchronously. Reflow now and
        // after each settling turn so the final survivors, rather than a pan
        // that is still waiting to disappear, receive the canonical cells.
        startCanvasPanLayoutSettle(layoutId, needed);

        // Rearrange remaining pans after a short delay for radio to process
        QTimer::singleShot(500, this, [this, layoutId]() {
            if (!m_workspaceController || !m_workspaceController->isEnabled()) {
                m_panStack->rearrangeLayout(layoutId);
            }
        });
        return;
    }
    if (needed == existing) {
        // Same count, just rearrange
        if (!canvasLayout) {
            m_panStack->rearrangeLayout(layoutId);
        }
        startCanvasPanLayoutSettle(layoutId, needed);
        return;
    }

    // Create additional pans to reach the needed count.
    // Keep existing pan(s) alive — no tear-down, no dangling signals.
    const int toCreate = needed - existing;
    if (m_panStack->count() + toCreate > m_radioModel.maxPanadapters()) {
        showPanadapterSliceCapacityMessage();
        return;
    }
    auto panIds = std::make_shared<QStringList>();

    // Collect existing pan IDs first (they'll be part of the layout)
    for (auto* applet : m_panStack->allApplets())
        panIds->append(applet->panId());

    qDebug() << "applyPanLayout: have" << existing << "pans, creating"
             << toCreate << "more for layout" << layoutId;

    if (canvasLayout) {
        startCanvasPanLayoutSettle(layoutId, needed);
    }
    createPansSequentially(layoutId, toCreate, panIds, 0);
}

void MainWindow::startCanvasPanLayoutSettle(const QString& layoutId,
                                            int expectedPanCount)
{
    if (!m_workspaceController || !m_workspaceController->isEnabled()) {
        return;
    }
    m_pendingCanvasPanLayoutId = layoutId;
    m_pendingCanvasPanLayoutTarget = expectedPanCount;
    const quint64 generation = ++m_canvasPanLayoutGeneration;
    settleCanvasPanLayout(layoutId, expectedPanCount, 25, generation);
}

void MainWindow::settleCanvasPanLayout(const QString& layoutId,
                                       int expectedPanCount,
                                       int attemptsRemaining,
                                       quint64 generation)
{
    if (m_shuttingDown || !m_panStack || generation != m_canvasPanLayoutGeneration) {
        return;
    }

    if (!m_workspaceController || !m_workspaceController->isEnabled()) {
        if (attemptsRemaining > 0) {
            QTimer::singleShot(200, this,
                               [this, layoutId, expectedPanCount,
                                attemptsRemaining, generation]() {
                settleCanvasPanLayout(layoutId, expectedPanCount,
                                      attemptsRemaining - 1, generation);
            });
        }
        return;
    }

    m_workspaceController->applyPanLayout(layoutId);
    const int actualPanCount =
        m_workspaceController->activeMainPanIdsForLayout().size();
    if (actualPanCount == expectedPanCount) {
        m_pendingCanvasPanLayoutId.clear();
        m_pendingCanvasPanLayoutTarget = -1;
        return;
    }
    if (attemptsRemaining <= 0) {
        qWarning() << "applyPanLayout: canvas settle expired for" << layoutId
                   << "expected" << expectedPanCount << "pans, found"
                   << actualPanCount;
        // Expiry is terminal. Only the disabled-canvas path above represents
        // a suspended selection that may resume when canvas mode returns.
        // Leaving an expired selection pending would let a later enable
        // overwrite geometry the operator arranged in the meantime.
        m_pendingCanvasPanLayoutId.clear();
        m_pendingCanvasPanLayoutTarget = -1;
        return;
    }

    QTimer::singleShot(200, this,
                       [this, layoutId, expectedPanCount, attemptsRemaining,
                        generation]() {
        settleCanvasPanLayout(layoutId, expectedPanCount,
                              attemptsRemaining - 1, generation);
    });
}


void MainWindow::showPanadapterSliceCapacityMessage()
{
    const int limit = m_radioModel.maxPanadapters();
    const QString model = m_radioModel.model().isEmpty()
        ? QStringLiteral("This radio")
        : m_radioModel.model();
    statusBar()->showMessage(
        QStringLiteral("Panadapter capacity is full (%1 supports %2 panadapter%3)")
            .arg(model)
            .arg(limit)
            .arg(limit == 1 ? QString() : QStringLiteral("s")),
        kPanadapterSliceCapacityStatusMs);
}

// ─── Band settings capture / restore ──────────────────────────────────────────

BandSnapshot MainWindow::captureCurrentBandState() const
{
    BandSnapshot snap;
    if (auto* s = activeSlice()) {
        snap.frequencyMhz  = s->frequency();
        snap.mode          = s->mode();
        snap.rxAntenna     = s->rxAntenna();
        snap.filterLow     = s->filterLow();
        snap.filterHigh    = s->filterHigh();
        snap.agcMode       = s->receiveAgcMode();
        snap.agcThreshold  = s->receiveAgcThreshold();
    }
    // Center and bandwidth are radio-authoritative — don't capture.
    if (auto* sw = spectrum()) {
        snap.minDbm          = sw->refLevel() - sw->dynamicRange();
        snap.maxDbm          = sw->refLevel();
        snap.spectrumFrac    = sw->spectrumFrac();
        snap.rfGain          = sw->rfGainValue();
        snap.wnbOn           = sw->wnbActive();
    }
    return snap;
}

void MainWindow::restoreBandState(const BandSnapshot& snap)
{
    m_updatingFromModel = true;
    if (auto* s = activeSlice()) {
        s->setMode(snap.mode);
        TuneCenteringResult result;
        if (auto* pan = m_radioModel.panadapter(s->panId())) {
            result.oldCenterMhz = pan->centerMhz();
            result.bandwidthMhz = pan->bandwidthMhz();
        }
        result.newCenterMhz = snap.frequencyMhz;
        result.followRevealTriggered = true;
        result.hardCenterUsed = true;
        logTunePolicyDecision("restore-band-state", TuneIntent::AbsoluteJump,
                              s->frequency(), snap.frequencyMhz, result);
        s->tuneAndRecenter(snap.frequencyMhz);
        if (!snap.rxAntenna.isEmpty())
            s->setRxAntenna(snap.rxAntenna);
        s->setFilterWidth(snap.filterLow, snap.filterHigh);
        if (!snap.agcMode.isEmpty())
            s->setAgcMode(snap.agcMode);
        s->recallAgcThreshold(snap.agcThreshold);
    }
    if (auto* pan = m_radioModel.activePanadapter()) {
        // Don't push center or bandwidth — slice tune recenters the pan and
        // the radio determines bandwidth. Pushing stale saved values causes
        // FFT/waterfall misalignment during the transition (#279, #291).
        // Replay optional display fields without unsupported-control notices.
        m_radioModel.requestPanDisplay(pan,
            {PanDisplayField::LevelRange, PanLevelRange{snap.minDbm, snap.maxDbm}},
            {}, /*announce=*/false);
        m_radioModel.requestPanDisplay(pan,
            {PanDisplayField::RfGain, snap.rfGain}, {}, /*announce=*/false);
    }
    m_radioModel.setPanWnb(snap.wnbOn);
    if (auto* sw = spectrum()) {
        sw->setSpectrumFrac(snap.spectrumFrac);
        sw->setRfGain(snap.rfGain);
        sw->setWnbActive(snap.wnbOn);
    }
    m_updatingFromModel = false;
}

// RADE / FreeDV / DAX methods live in MainWindow_DigitalModes.cpp (#3351 Phase 1e).

// StreamDeck native integration removed — drive it over TCI instead.

// ─── Applet-panel pop-out (#1713 Phase 6) ───────────────────────────────────
//
// The whole AppletPanel widget (tray buttons + S-Meter + scrollable stack)
// can live either inside m_splitter at the end of the row, or as the sole
// content of its own top-level window.  Reparenting transfers Qt ownership
// cleanly; the splitter pane collapses to zero width when the panel floats,
// and restores to its remembered width when it docks back.
void MainWindow::floatAppletPanel()
{
    if (!m_appletPanel || !m_splitter) return;
    if (m_appletPanelFloatWindow) return;  // already floating

    const bool frameless = framelessWindowEnabled();
    Qt::WindowFlags flags = Qt::Window;
    if (frameless) flags |= Qt::FramelessWindowHint;
    // Build 1058 (operator, 13.12: "once hidden by its button I can no longer
    // bring it back -- that is fine, but then the minimize and maximize
    // buttons are useless; only the x stays"). Owned since 1057, the window
    // has no taskbar button: minimized, it could not be restored. The system
    // frame gets a title and the close button only.
    else
        flags |= Qt::CustomizeWindowHint | Qt::WindowTitleHint | Qt::WindowCloseButtonHint;

    // ANAN fork build 1057 (operator, 13.12: "can the detached panel be
    // given priority over the main window, so it does not go to the
    // background when the focus changes?"). Owned by the main window (a
    // Qt::Window with a parent): Windows keeps an owned window above its
    // owner -- as the floating applets -- but not above other programs.
    // An owned window has no taskbar button of its own and hides with the
    // minimized owner, unless "Show Applets when minimized" hands it over
    // (handOffFloatingApplets).
    m_appletPanelFloatWindow = new QWidget(this, flags);
    m_appletPanelFloatWindow->setWindowTitle("AetherSDR — Applet Panel");
    m_appletPanelFloatWindow->setAttribute(Qt::WA_DeleteOnClose, false);
    m_appletPanelFloatWindow->setAttribute(Qt::WA_QuitOnClose, false);
    m_appletPanelFloatWindow->setAttribute(Qt::WA_StyledBackground, true);
    applyAppTheme(m_appletPanelFloatWindow);
    auto* layout = new QVBoxLayout(m_appletPanelFloatWindow);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // Project frameless title bar (drag-to-move, double-click maximize,
    // min/max/close trio).  Only added when frameless is on; the system
    // frame supplies its own title bar in non-frameless mode.
    if (frameless) {
        auto* titleBar = new FramelessWindowTitleBar(
            QStringLiteral("AetherSDR — Applet Panel"),
            m_appletPanelFloatWindow);
        titleBar->setCloseOnly(true);   // build 1058: only the x
        layout->addWidget(titleBar);
    }

    m_appletPanel->setParent(m_appletPanelFloatWindow);
    layout->addWidget(m_appletPanel);
    m_appletPanel->show();

    // 8-axis edge resize for the frameless variant — same install pattern
    // as the floating dialogs and the main window.  The resizer no-ops
    // when the system frame is on, so installing unconditionally is safe.
    FramelessResizer::install(m_appletPanelFloatWindow);
    // Qt auto-redistributes remaining splitter slots once the panel
    // is reparented out; we don't need to touch the sizes manually.

    // Restore last-known window geometry or default.
    const QByteArray geom = QByteArray::fromBase64(
        AppSettings::instance()
            .value("AppletPanelFloatGeometry", "").toByteArray());
    if (!geom.isEmpty()) {
        m_appletPanelFloatWindow->restoreGeometry(geom);
        // restoreGeometry() faithfully restores a MAXIMIZED/FULLSCREEN state
        // if one was ever captured — and the geometry is re-saved on every
        // Move/Resize, so a single accidental maximize (double-clicking the
        // float window's title bar is enough) poisons the setting and every
        // later pop-out opens the panel full-screen.  A 260 px applet rail
        // maximized across the display is never what the operator wants, so
        // the state is dropped on restore and a clean geometry is written
        // back, healing an already-poisoned config on first use.
        if (m_appletPanelFloatWindow->isMaximized()
            || m_appletPanelFloatWindow->isFullScreen()) {
            const QRect restoredNormalGeometry =
                m_appletPanelFloatWindow->normalGeometry();
            m_appletPanelFloatWindow->setWindowState(
                m_appletPanelFloatWindow->windowState()
                & ~(Qt::WindowMaximized | Qt::WindowFullScreen));
            if (restoredNormalGeometry.isValid()
                && !restoredNormalGeometry.isEmpty()) {
                m_appletPanelFloatWindow->setGeometry(restoredNormalGeometry);
            } else {
                m_appletPanelFloatWindow->resize(320, 720);
            }
            AppSettings::instance().setValue(
                "AppletPanelFloatGeometry",
                m_appletPanelFloatWindow->saveGeometry().toBase64());
            AppSettings::instance().save();
        }
    } else {
        m_appletPanelFloatWindow->resize(320, 720);
    }
    // ANAN fork build 1213 (operator, 29.12: "the panel comes back in some
    // earlier state -- its place and size must be kept every time it is
    // hidden, the hotkey included"). The window's own rectangle, recorded
    // while it was shown (rememberAppletPanelFloatRect), wins over the Qt
    // geometry blob -- that one was also written from a window already
    // hidden or torn down. Used only when it is still on a screen.
    {
        const QStringList parts = AppSettings::instance()
            .value(QStringLiteral("AppletPanelFloatRect"), QString()).toString()
            .split(QLatin1Char(','));
        if (parts.size() == 4) {
            const QRect r(parts[0].toInt(), parts[1].toInt(),
                          parts[2].toInt(), parts[3].toInt());
            bool onScreen = false;
            for (QScreen* sc : QGuiApplication::screens()) {
                if (sc && sc->availableGeometry().intersects(r)) {
                    onScreen = true;
                    break;
                }
            }
            if (r.width() > 0 && r.height() > 0 && onScreen) {
                m_appletPanelFloatWindow->setGeometry(r);
                qInfo() << "Applet panel: detached window restored at" << r;
            } else {
                qInfo() << "Applet panel: saved detached rect" << r << "not used (off screen)";
            }
        }
    }

    // Track geometry changes live so the saved position/size stays
    // current without a per-tick timer.
    m_appletPanelFloatWindow->installEventFilter(this);

    // On close → dock back (unchecks the menu action via its own
    // toggled handler, which re-enters dockAppletPanel).  Using
    // QObject::connect with a lambda so we don't need to subclass.
    connect(m_appletPanelFloatWindow, &QObject::destroyed,
            this, [this]() {
        m_appletPanelFloatWindow = nullptr;
    });
    // ANAN fork build 1212: the hotkey keeps the main window active.
    if (m_appletPanelFloatShowQuiet)
        m_appletPanelFloatWindow->setAttribute(Qt::WA_ShowWithoutActivating, true);
    m_appletPanelFloatWindow->show();
    if (m_appletPanelFloatShowQuiet)
        m_appletPanelFloatWindow->setAttribute(Qt::WA_ShowWithoutActivating, false);
}

// ANAN fork build 1213: the detached panel's place and size, recorded only
// while its window is shown in the normal state -- never from a window being
// hidden, minimized, maximized or torn down.
void MainWindow::rememberAppletPanelFloatRect()
{
    QWidget* const w = m_appletPanelFloatWindow;
    if (!w || !w->isVisible() || w->isMinimized() || w->isMaximized() || w->isFullScreen())
        return;
    const QRect r = w->geometry();
    if (r.width() <= 0 || r.height() <= 0)
        return;
    AppSettings::instance().setValue(QStringLiteral("AppletPanelFloatGeometry"),
                                     w->saveGeometry().toBase64());
    AppSettings::instance().setValue(QStringLiteral("AppletPanelFloatRect"),
        QStringLiteral("%1,%2,%3,%4").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height()));
}

void MainWindow::dockAppletPanel()
{
    if (!m_appletPanel || !m_splitter) return;
    if (!m_appletPanelFloatWindow) return;  // already docked

    // Save geometry before tearing the window down.
    // Build 1213: only from a window still shown (the hotkey hides it first,
    // the X has closed it); otherwise what was recorded while it was shown
    // stands. Written out now, not at the next save.
    rememberAppletPanelFloatRect();
    AppSettings::instance().save();

    // Reparent back to the splitter.  addWidget appends, which is
    // the correct position (last slot) matching the pre-float layout.
    m_appletPanel->setParent(m_splitter);
    m_splitter->addWidget(m_appletPanel);
    m_appletPanel->show();

    // Re-apply the canonical 4-slot layout the app uses at startup:
    // CWX=0, DVK=0, center=stretch, applet=260px.  Using fixed sizes
    // instead of saveState()/restoreState() because the saved state
    // is unreliable in the launch-with-float case — saveState() fires
    // at a QTimer::singleShot(0) turn before the splitter has fully
    // laid out, producing captured sizes that don't match the
    // post-show window width.  The splitter isn't user-draggable for
    // applet width anyway (startup always forces 260), so recomputing
    // is both simpler and deterministic.
    const int centerWidth = std::max(400, m_splitter->width() - 260);
    m_splitter->setSizes({0, 0, centerWidth, 260});

    // Restore the user's last-known dock side and re-sync the title-bar
    // icon.  addWidget above places the panel in the right slot; if the
    // user last had it docked left, setAppletPanelDockedLeft moves it
    // back, re-applies sizes by widget identity, and updates the dock-
    // side icon.  Calling it for right-dock is a no-op for layout but
    // still re-syncs the icon, which would otherwise stay stuck on the
    // pre-float side highlight.
    const bool dockedLeft = AppSettings::instance()
        .value("AppletPanelDockedLeft", "False").toString() == "True";
    setAppletPanelDockedLeft(dockedLeft);

    m_appletPanelFloatWindow->removeEventFilter(this);
    m_appletPanelFloatWindow->deleteLater();
    m_appletPanelFloatWindow = nullptr;
}

static double roundToHundredHz(double freqMhz)
{
    return std::round(freqMhz * 10000.0) / 10000.0;
}

void MainWindow::applySHistoryEnabled(bool on)
{
    m_sHistoryEnabled = on;
    AppSettings::instance().setValue("SHistoryMarkersEnabled", on ? "True" : "False");
    AppSettings::instance().save();
    if (m_shuttingDown || !m_panStack) return;
    for (auto* a : m_panStack->allApplets()) {
        a->spectrumWidget()->setShowSHistory(on);
    }
    if (!on && !m_sHistoryQrmEnabled) {
        m_sHistoryData.clear();
        m_sHistoryPanState.clear();
        for (auto* a : m_panStack->allApplets()) {
            a->spectrumWidget()->setSHistoryMarkers({});
        }
    }
}

void MainWindow::applySHistoryQrmEnabled(bool on)
{
    m_sHistoryQrmEnabled = on;
    AppSettings::instance().setValue("SHistoryQrmEnabled", on ? "True" : "False");
    AppSettings::instance().save();
    if (m_shuttingDown || !m_panStack) return;
    for (auto* a : m_panStack->allApplets()) {
        a->spectrumWidget()->setShowSHistoryQrm(on);
    }
    if (!on && !m_sHistoryEnabled) {
        m_sHistoryData.clear();
        m_sHistoryPanState.clear();
        for (auto* a : m_panStack->allApplets()) {
            a->spectrumWidget()->setSHistoryMarkers({});
        }
    }
}

void MainWindow::rebuildSHistoryForPan(const QString& panId)
{
    if (m_shuttingDown || !m_panStack) return;
    auto* sw = m_panStack->spectrum(panId);
    if (!sw) return;

    constexpr qint64 kQrmWindowMs       = 15000; // timestamp retention window
    constexpr qint64 kHitWindowMs       = 1000;
    constexpr int    kMinHits           = 1;
    constexpr qint64 kQualifyMs         = 3000;  // min age before a new signal becomes visible
    constexpr int    kQualifyMinHits    = 3;     // min detections within kQualifyMs to qualify
    // SpotHub Display tab → Signal History → "QRM Gate" slider; default 6 s.
    const qint64 kNarrowQrmGateMs = std::clamp(
        AppSettings::instance().value("SHistoryQrmGateS", 6).toInt(),
        3, 30) * 1000LL;
    // Require 70% frame occupancy over 6 s, derived from observed fps rather than
    // the old hard-coded 105 (which assumed 25 fps and broke at 10 fps or 60 fps).
    const float observedFps = m_sHistoryPanState.value(panId).fpsEwma;
    const int   kNarrowQrmHitsNeeded = static_cast<int>(
        std::clamp(observedFps * (kNarrowQrmGateMs / 1000.0f) * 0.70f, 30.0f, 500.0f));
    constexpr qint64 kVoiceToQrmMs      = 120000;
    constexpr qint64 kHideAfterMs       = 30000; // past-signals history window

    const qint64 now           = QDateTime::currentMSecsSinceEpoch();
    auto&        entries       = m_sHistoryData[panId];
    const qint64 suppressUntil = m_sHistoryPanState.value(panId).suppressUntilMs;

    for (auto& e : entries) {
        // Keep 30 s of timestamps for QRM assessment.
        e.hitTimestamps.erase(
            std::remove_if(e.hitTimestamps.begin(), e.hitTimestamps.end(),
                [now](qint64 t) { return (now - t) > kQrmWindowMs; }),
            e.hitTimestamps.end());

        // How many hits in the last 1 second (display gate).
        const int recentHits1s = static_cast<int>(std::count_if(
            e.hitTimestamps.constBegin(), e.hitTimestamps.constEnd(),
            [now](qint64 t) { return (now - t) <= kHitWindowMs; }));
        const bool currentlyActive = (recentHits1s >= kMinHits);

        // Detect any gap > 1 s in the retained timestamp window.
        bool hasVoiceGap = false;
        constexpr qint64 kMaxQrmGapMs = 1000;
        for (int ti = 1; ti < e.hitTimestamps.size() && !hasVoiceGap; ++ti) {
            if ((e.hitTimestamps[ti] - e.hitTimestamps[ti - 1]) > kMaxQrmGapMs) {
                hasVoiceGap = true;
            }
        }
        if (hasVoiceGap) { e.lastGapMs = now; }

        // QRM classification:
        //   Voice-width (≥1.8 kHz, ≤8 kHz): require 2 unbroken minutes.
        //   True narrow (< 1.8 kHz) / wideband (> 8 kHz): QRM after 6 s of
        //   continuous presence with no gap (checked via lastGapMs so gaps that
        //   age out of the 15 s timestamp window are still honoured).
        // CNN override: if carrierScore > 0.70, treat as narrow carrier even if
        // width falls in the voice range.  Threshold is conservative to avoid
        // mis-classifying real voice.  Has no effect when ONNX is absent (score stays 0.5).
        const bool cnnSaysCarrier = (e.carrierScore > 0.70f);
        const bool isVoiceWidth   = !cnnSaysCarrier
                                    && (e.widthHz >= 1800.0 && e.widthHz <= 8000.0);
        bool qrmQualified;
        if (isVoiceWidth) {
            qrmQualified = (now - e.lastGapMs) >= kVoiceToQrmMs;
        } else {
            const int hitsIn6s = static_cast<int>(std::count_if(
                e.hitTimestamps.constBegin(), e.hitTimestamps.constEnd(),
                [now, kNarrowQrmGateMs](qint64 t) { return (now - t) <= kNarrowQrmGateMs; }));
            // Use lastGapMs so gaps that fell out of the 15 s window still
            // prevent a voice-like signal from being misclassified as QRM.
            const bool noRecentGap = (now - e.lastGapMs) >= kNarrowQrmGateMs;
            qrmQualified = (now - e.firstDetectedMs) >= kNarrowQrmGateMs
                           && noRecentGap
                           && (hitsIn6s >= kNarrowQrmHitsNeeded);
        }
        e.suspectQrm = currentlyActive && qrmQualified && !hasVoiceGap;

        // Hide visible markers absent for 30 seconds (the "past signals" history window).
        if (e.visible && !currentlyActive && (now - e.lastSeenMs) > kHideAfterMs) {
            e.visible = false;
        }

        if (!e.visible) {
            // < 1800 Hz: narrow carrier — QRM-only
            // 1800–8000 Hz: voice path (includes the 1800–2300 Hz borderline zone)
            // > 8000 Hz: wideband interference — QRM-only
            const bool isNarrowCarrier   = (e.widthHz < 1800.0);
            const bool isWidebandCarrier = (e.widthHz > 8000.0);
            if (isNarrowCarrier || isWidebandCarrier) {
                if (e.suspectQrm) { e.visible = true; }
            } else if (currentlyActive) {
                // Qualify by total age since first detection, not streak length.
                // Bursty signals (pileups, intermittent operators) qualify as soon
                // as they have been known for kQualifyMs AND have accumulated at
                // least kQualifyMinHits detections in that window.  This rejects
                // transient noise that appears once and disappears while still
                // allowing intermittent but real signals (pileups, bursty digital).
                const qint64 requiredMs = e.confirmedVoice ? 2000LL : kQualifyMs;
                const int hitsInQualify = static_cast<int>(std::count_if(
                    e.hitTimestamps.constBegin(), e.hitTimestamps.constEnd(),
                    [now, requiredMs](qint64 t) { return (now - t) <= requiredMs; }));
                const bool enoughHits = e.confirmedVoice || (hitsInQualify >= kQualifyMinHits);
                if ((now - e.firstDetectedMs) >= requiredMs && enoughHits && now >= suppressUntil) {
                    e.visible = true;
                    if (!e.suspectQrm) { e.confirmedVoice = true; }
                }
            }
        }
    }

    // SpotHub Display tab → Signal History colour pickers feed these.
    // Defaults preserve historical look (amber for voice, red for QRM).
    const QColor signalsCol(AppSettings::instance()
        .value("SHistoryColorSignals", "#FFC800").toString());
    const QColor qrmCol(AppSettings::instance()
        .value("SHistoryColorQrm",     "#FF0000").toString());
    QVector<SpectrumWidget::SpotMarker> markers;
    for (const auto& e : entries) {
        if (!e.visible) { continue; }
        const bool isQrm = e.suspectQrm;
        const QString label = isQrm
            ? (QStringLiteral("QRM") + AetherSDR::sLabel(e.peakDbm).mid(1))
            : AetherSDR::sLabel(e.peakDbm);
        const QColor col = isQrm ? qrmCol : signalsCol;
        const QString comment = isQrm
            ? QStringLiteral("QRM width=%1 Hz").arg(e.widthHz, 0, 'f', 0)
            : QStringLiteral("Voice width=%1 Hz").arg(e.widthHz, 0, 'f', 0);
        markers.append({
            -1,
            label,
            roundToHundredHz(e.freqMhz),
            col.name(),
            e.mode,
            col,
            isQrm ? QStringLiteral("QRM") : QStringLiteral("SHistory"),
            {},
            comment,
            e.lastSeenMs,
            {}
        });

        // Double mark: voice operator detected on top of a QRM-classified entry.
        // Emit an additional voice marker so the operator can see both the
        // interference AND the person trying to work through it simultaneously.
        // The voice marker ages out independently (30 s after last voice-width hit).
        if (isQrm && (now - e.voiceOverQrmLastMs) < kHideAfterMs) {
            markers.append({
                -1,
                AetherSDR::sLabel(e.peakDbm),
                roundToHundredHz(e.freqMhz),
                signalsCol.name(),
                e.mode,
                signalsCol,
                QStringLiteral("SHistory"),
                {},
                QStringLiteral("Voice on QRM ch, width=%1 Hz").arg(e.widthHz, 0, 'f', 0),
                e.voiceOverQrmLastMs,
                {}
            });
        }
    }
    sw->setSHistoryMarkers(markers);
}

void MainWindow::expireSHistoryMarkers()
{
    if (m_shuttingDown || !m_panStack) return;
    if (!m_sHistoryEnabled && !m_sHistoryQrmEnabled) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // Per-tick read keeps the slider live — fires once a second, AppSettings
    // reads are an in-memory hash lookup so the cost is negligible.
    const qint64 kLifetimeMs = std::clamp(
        AppSettings::instance().value("SHistoryLifetimeS", 60).toInt(),
        15, 300) * 1000LL;
    for (auto it = m_sHistoryData.begin(); it != m_sHistoryData.end(); ++it) {
        auto& entries = it.value();
        entries.erase(
            std::remove_if(entries.begin(), entries.end(),
                [now, kLifetimeMs](const SHistoryEntry& e) {
                    return (now - e.lastSeenMs) > kLifetimeMs;
                }),
            entries.end());
        // Rebuild unconditionally: hit-window timestamps age out every second
        // even when no new detections arrive, which hides markers whose peaks
        // have fallen below the 25% threshold.
        rebuildSHistoryForPan(it.key());
    }
}

void MainWindow::onSpectrumReadyForSHistory(quint32 streamId, const QVector<float>& bins, qint64 emittedNs)
{
    Q_UNUSED(emittedNs);
    const bool perfEnabled = PerfTelemetry::instance().enabled();
    const qint64 perfStartNs = perfEnabled ? PerfTelemetry::nowNs() : 0;

    if (m_shuttingDown || !m_panStack || (!m_sHistoryEnabled && !m_sHistoryQrmEnabled)) {
        if (perfEnabled)
            PerfTelemetry::instance().recordSHistorySkipped();
        return;
    }

    // Build voice-only frequency ranges from the active band plan once per frame
    QVector<QPair<double, double>> voiceRanges;
    if (m_bandPlanMgr) {
        for (const auto& seg : m_bandPlanMgr->segments()) {
            if (AetherSDR::isVoiceSegmentLabel(seg.label))
                voiceRanges.append({seg.lowMhz, seg.highMhz});
        }
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    bool processedFrame = false;
    for (auto* pan : m_radioModel.panadapters()) {
        if (pan->panStreamId() != streamId) continue;
        processedFrame = true;

        const QString panId = pan->panId();
        auto& state = m_sHistoryPanState[panId];
        // Only reset on a genuine band change (centre shifts by >500 kHz).
        // Zoom (bandwidth change) must NOT clear markers — the operator
        // zooms in to inspect signals that are already marked.
        const bool bandChanged =
            std::abs(state.centerMhz - pan->centerMhz()) > 0.5;
        state.centerMhz    = pan->centerMhz();
        state.bandwidthMhz = pan->bandwidthMhz();
        // Track observed frame rate (EWMA) so QRM hit thresholds adapt to
        // actual pan fps rather than assuming 25 fps.
        if (state.lastFrameMs > 0) {
            const float dtSec = static_cast<float>(now - state.lastFrameMs) / 1000.0f;
            if (dtSec > 0.0f && dtSec < 1.0f) {  // ignore stale gaps (pan was paused)
                constexpr float kFpsAlpha = 0.05f;
                state.fpsEwma = state.fpsEwma * (1.0f - kFpsAlpha)
                              + (1.0f / dtSec) * kFpsAlpha;
            }
        }
        state.lastFrameMs = now;
        if (bandChanged) {
            state.suppressUntilMs = now + 10000;
            m_sHistoryData.remove(panId);
            m_spectrogramBuffers.remove(panId);  // old frames are for a different band
        }

        // Read the noise floor that the spectrum widget has already measured
        // from this pan's live FFT stream — no hardcoded dBm, adapts to the
        // current band, antenna, and preamp setup automatically.
        auto* panStack = m_panStack;
        SpectrumWidget* sw = panStack ? panStack->spectrum(pan->panId()) : nullptr;
        const float noiseFloor = sw ? sw->noiseFloorDbm() : -1000.0f;

        // Use the active slice mode so USB pans only show USB markers and
        // LSB pans only show LSB markers — no more double-marking one signal.
        QString sliceMode;
        for (auto* slice : m_radioModel.slices()) {
            if (slice && slice->panId() == pan->panId()) {
                sliceMode = slice->mode();
                break;
            }
        }

        // Push this frame into the spectrogram buffer for CNN classification.
        auto& bufPtr = m_spectrogramBuffers[panId];
        if (!bufPtr) { bufPtr = std::make_shared<AetherSDR::SpectrogramBuffer>(); }
        bufPtr->push(bins, pan->centerMhz(), pan->bandwidthMhz());

        const auto detected =
            AetherSDR::detectVoiceSignals(bins, pan->centerMhz(), pan->bandwidthMhz(),
                                          voiceRanges, noiseFloor, sliceMode);
        auto& entries = m_sHistoryData[panId];
        for (const auto& sig : detected) {
            bool found = false;
            for (auto& e : entries) {
                // Merge window: 2 kHz for voice signals — large enough to absorb
                // frame-to-frame edge jitter (bin quantisation + ±400 Hz gap-fill
                // ≈ up to ~700 Hz shift), small enough to stay below the minimum
                // SSB channel spacing of 2.7 kHz so adjacent stations get their
                // own entries.  Half the signal width for wideband QRM so
                // frame-to-frame centre drift doesn't create duplicates.
                const double mergeHz = (sig.widthHz > 8000.0)
                    ? sig.widthHz / 2.0 : 2000.0;
                if (std::abs(e.freqMhz - sig.freqMhz) < mergeHz / 1e6) {
                    e.lastSeenMs = now;
                    e.hitTimestamps.append(now);
                    // Track widest detection: a signal can look narrow when weak
                    // but wider at peak — the widest seen determines classification.
                    e.widthHz = std::max(e.widthHz, sig.widthHz);
                    if (sig.peakDbm > e.peakDbm) {
                        e.peakDbm = sig.peakDbm;
                        e.freqMhz = sig.freqMhz;
                    }
                    // Voice over QRM: if this entry is already QRM-classified
                    // and the current detection is voice-width, flag for double
                    // marking so both a red QRM and a gold voice marker appear.
                    if (e.suspectQrm
                            && sig.widthHz >= 1800.0 && sig.widthHz <= 8000.0) {
                        e.voiceOverQrmLastMs = now;
                    }
                    found = true;
                    break;
                }
            }
            if (!found) {
                SHistoryEntry newEntry;
                newEntry.freqMhz         = sig.freqMhz;
                newEntry.peakDbm         = sig.peakDbm;
                newEntry.mode            = sig.mode;
                newEntry.firstDetectedMs = now;
                newEntry.lastSeenMs      = now;
                newEntry.widthHz         = sig.widthHz;
                newEntry.hitTimestamps   = {now};
                newEntry.lastGapMs       = now;  // treat appearance as a gap reset
                entries.append(std::move(newEntry));
            }
        }
        // CNN classification for borderline-width entries (1800–2500 Hz).
        // Runs only when the model is loaded; gracefully skipped otherwise.
        if (m_signalClassifier.isLoaded()) {
            const auto cit = m_spectrogramBuffers.constFind(panId);
            AetherSDR::SpectrogramBuffer* buf = (cit != m_spectrogramBuffers.constEnd()) ? cit->get() : nullptr;
            if (buf != nullptr) {
                if (buf->frameCount() >= AetherSDR::SpectrogramBuffer::kMaxFrames) {
                    for (auto& e : entries) {
                        if (e.widthHz >= 1800.0 && e.widthHz <= 2500.0) {
                            const double patchWidthMhz = e.widthHz * 2.0 / 1.0e6;
                            const QVector<float> patch =
                                buf->extractPatch(e.freqMhz, patchWidthMhz);
                            if (!patch.isEmpty()) {
                                const AetherSDR::ClassifierResult res =
                                    m_signalClassifier.classify(
                                        patch,
                                        AetherSDR::SpectrogramBuffer::kMaxFrames,
                                        AetherSDR::SpectrogramBuffer::kPatchFreqBins);
                                if (res.valid) {
                                    // EMA α = 0.15 — gradual update, resilient to
                                    // single-frame misclassification
                                    constexpr float kAlpha = 0.15f;
                                    e.carrierScore = e.carrierScore * (1.0f - kAlpha)
                                                   + res.carrierProb * kAlpha;
                                }
                            }
                        }
                    }
                }
            }
        }

        // Always rebuild so hit-window expiry hides markers promptly
        // even when nothing was detected this frame.
        rebuildSHistoryForPan(panId);
        break;
    }

    if (perfEnabled) {
        if (processedFrame) {
            PerfTelemetry::instance().recordSHistoryProcessed(
                static_cast<double>(PerfTelemetry::nowNs() - perfStartNs) / 1000000.0);
        } else {
            PerfTelemetry::instance().recordSHistorySkipped();
        }
    }
}

} // namespace AetherSDR

namespace AetherSDR {

// Build 269 (operator, 11.11): a quick-memory button restores the view too --
// the receiver rate, the pan centre and its zoom; with the slice frequency
// that puts the filter where it was on the pan.
void MainWindow::captureBandStackView(SliceModel* slice, BandStackEntry& entry)
{
    entry.sampleRateHz = anan::AnanUiState::instance().sampleRateHz;
    if (auto* pan = slice ? m_radioModel.panadapter(slice->panId()) : nullptr) {
        entry.panCenterMhz = m_radioModel.effectivePanCenterMhz(pan->panId());
        entry.panBandwidthMhz = m_radioModel.effectivePanBandwidthMhz(pan->panId());
    }
}

void MainWindow::restoreBandStackView(SliceModel* slice, const BandStackEntry& e)
{
    if (!slice || !(e.panCenterMhz > 0.0) || !(e.panBandwidthMhz > 0.0))
        return;
    const QString panId = slice->panId();
    if (!m_radioModel.panadapter(panId))
        return;
    ztbStore(slice->sliceId(), e.frequencyMhz, e.panCenterMhz, e.panBandwidthMhz);   // build 662
    m_radioModel.requestPanCenter(panId, e.panCenterMhz, e.panBandwidthMhz,
                                  IRadioBackend::PanCenterIntent::Range);
}

void MainWindow::recallBandStackEntry(SliceModel* slice, const BandStackEntry& e)
{
    if (!slice)
        return;
    // Build 452: an entry with the common snapshot recalls it as a band button
    // and a station memory do; older entries and a Flex use the fields below.
    if (!e.recallJson.isEmpty() && !m_radioModel.usesFlexCommandPlane()) {
        applyRecallSnapshot(slice, RecallSnapshot::fromText(e.recallJson), true);
        return;
    }
        int id = slice->sliceId();

        // Mode first (affects filter ranges). The HL2's data-mode AGC relies
        // on this order; hl2_bandstack_digital_agc_test replays it.
        if (slice->mode() != e.mode) {
            slice->setMode(e.mode);
        }
        applyTuneRequest(slice, e.frequencyMhz,
                         TuneIntent::AbsoluteJump, "bandstack-recall");
        // Filter
        if (e.filterLow != 0 || e.filterHigh != 0) {
            slice->setFilterWidth(e.filterLow, e.filterHigh);
        }
        // Antennas
        if (!e.rxAntenna.isEmpty() && e.rxAntenna != slice->rxAntenna()) {
            m_radioModel.sendCommand(QString("slice set %1 rxant=%2").arg(id).arg(e.rxAntenna));
        }
        if (!e.txAntenna.isEmpty() && e.txAntenna != slice->txAntenna()) {
            m_radioModel.sendCommand(QString("slice set %1 txant=%2").arg(id).arg(e.txAntenna));
        }
        // AGC while KiwiSDR external receive audio replaces the slice: the
        // bookmark holds the RADIO's AGC, which the SliceModel setters would
        // write into the KiwiSDR AGC, so it goes as wire text here and
        // recallBandStackReceiveDsp() below leaves the AGC alone.
        if (slice->externalReceiveReplacementActive()) {
            if (!e.agcMode.isEmpty() && e.agcMode != slice->agcMode()) {
                m_radioModel.sendCommand(QString("slice set %1 agc_mode=%2").arg(id).arg(e.agcMode));
            }
            if (!slice->automaticAgcThresholdActiveOrPending()
                && e.agcThreshold != slice->agcThreshold()) {
                m_radioModel.sendCommand(QString("slice set %1 agc_threshold=%2").arg(id).arg(e.agcThreshold));
            }
        }
        // Volume
        if (static_cast<int>(slice->audioGain()) != e.audioGain) {
            slice->setAudioGain(static_cast<float>(e.audioGain));
        }
        // AGC (outside KiwiSDR replacement), NB and NR through the SliceModel
        // setters, so they reach every backend, not only a command plane.
        m_radioModel.recallBandStackReceiveDsp(slice, e);
        // Stored WNB values are optional replay, not individual control actions.
        if (auto* pan = m_radioModel.activePanadapter()) {
            if (e.wnbOn != pan->wnbActive()) {
                m_radioModel.requestPanDisplay(pan, {PanDisplayField::Wnb, e.wnbOn},
                    {}, /*announce=*/false);
            }
            if (e.wnbLevel != pan->wnbLevel()) {
                m_radioModel.requestPanDisplay(pan, {PanDisplayField::WnbLevel, e.wnbLevel},
                    {}, /*announce=*/false);
            }
        }
    // Build 269: the pan centre and zoom last, so the filter sits where it
    // was on the pan; once more after the tune's own pan-follow has settled.
    restoreBandStackView(slice, e);
    const int sliceId = slice->sliceId();
    QTimer::singleShot(300, this, [this, e, sliceId] {
        if (SliceModel* s = activeSlice(); s && s->sliceId() == sliceId)
            restoreBandStackView(s, e);
    });
}

} // namespace AetherSDR
