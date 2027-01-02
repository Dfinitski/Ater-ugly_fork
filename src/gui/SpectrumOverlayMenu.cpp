#include "SpectrumOverlayMenu.h"

#include <QApplication>
#include <QMouseEvent>
#include <QWindow>
#include "FrontEndOverloadIndicator.h"
#include "core/AppSettings.h"
#include "core/backends/anan/AnanUiState.h"
#include "core/backends/anan/P2Protocol.h"   // build 724: kHl2GainAtZeroAttDb
#include "core/TxKeyingMarker.h"
#include "AntennaChoiceGate.h"
#include "DeclaredBandMenuPolicy.h"
#include "DisplaySettings.h"
#include "DspParamPopup.h"
#include "MemoryBrowsePanel.h"
#include "SpectrumWidget.h"
#include "SpectrumOverlayWheelGuard.h"
#include "AutoBlackMode.h"
#include "WaterfallImpulseBlanker.h"
#include "GuardedSlider.h"
#include "FftTraceDecomb.h"
#include "FftTraceSmoothing.h"
#include "ComboStyle.h"
#include "Theme.h"
#include "core/GpuSelector.h"
#include "models/SliceModel.h"
#include "models/BandPlanManager.h"
#include "models/BandDefs.h"
#include "models/BandSettings.h"

#include <QPushButton>
#include <QSpinBox>
#include <QPainter>
#include "ThemedImageCache.h"
#include <QComboBox>
#include <QStandardItemModel>
#include <QSlider>
#include <QLabel>
#include <QAccessible>
#include <QAccessibleEvent>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QEvent>
#include <QFrame>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QFontMetrics>
#include <QColorDialog>
#include <QRegularExpression>
#include <QColorDialog>

#include <algorithm>
#include <cmath>
#include <optional>
#include <QPointer>
#include <QTimer>   // build 1010

#include "core/ThemeManager.h"
#include "ButtonStyles.h"

namespace AetherSDR {

static constexpr int BTN_W = 68;
static constexpr int BTN_H = 22;
static constexpr int WF_RATE_SLIDER_MIN = 1;
static constexpr int WF_RATE_SLIDER_MAX = 100;
// The control is a 1..100 waterfall-rate value. The tooltip describes percent
// semantics, but the label intentionally shows only the number.
//
// Firmware 4.2.18 behavior is counterintuitive from the field name: the tested
// UI direction is value 1 slowest and value 100 fastest, and that value is sent
// directly as line_duration. Do not invert this mapping based on the protocol
// field name alone.
static constexpr int WF_LINE_DURATION_MIN_MS = 1;
static constexpr int WF_LINE_DURATION_MAX_MS = 100;

SliceModel* antennaTargetSliceForPan(RadioModel* radioModel,
                                     SliceModel* currentSlice,
                                     const QString& panId)
{
    if (currentSlice && (panId.isEmpty() || currentSlice->panId() == panId)) {
        return currentSlice;
    }

    if (radioModel && !panId.isEmpty()) {
        for (SliceModel* candidate : radioModel->slices()) {
            if (candidate && candidate->panId() == panId) {
                return candidate;
            }
        }
    }

    return currentSlice;
}

// FFT Smooth / De-comb value label: 0 is "Off", anything else the number.
// NB Blank slider value (5..95 = threshold 1.05..1.95) as the dB rise it
// stands for on an absolute row (WaterfallImpulseBlanker::dbMargin).
static QString blankerMarginText(int sliderValue)
{
    return QStringLiteral("%1 dB").arg(
        AetherSDR::WaterfallImpulseBlanker::dbMargin(1.0f + sliderValue / 100.0f), 0, 'f', 1);
}

static QString offOrValueText(int value)
{
    return value == 0 ? SpectrumOverlayMenu::tr("Off") : QString::number(value);
}

static QString rateSliderLabelText(int sliderValue)
{
    return QString::number(sliderValue);
}

// THE AUTO CHECKBOX'S STANDING HELP TEXT, hoisted out of the constructor so the
// one place that temporarily replaces it can put it back.
// setAutoRfGainRefusalDescription writes a refusal over this tooltip; clearing
// that refusal to an EMPTY tooltip would not be the pre-refusal state either,
// so the clear restores this literal rather than QString().
static QString autoRfGainHelpToolTip()
{
    return QStringLiteral(
        "Automatic RF Gain — reduces gain when the radio's converter clips.\n"
        "The slider becomes the CEILING: this can only take gain away, never add.\n"
        "Off by default. Does nothing while transmitting.");
}

static constexpr int kKiwiSdrWaterfallRateMax = 4;

static QString kiwiWaterfallDbText(int db)
{
    return QStringLiteral("%1 dBm").arg(db);
}

static int reserveValueLabelText(QLabel* label, const QString& text,
                                 int minimumWidth)
{
    if (!label) {
        return minimumWidth;
    }

    constexpr int kHorizontalPadding = 6;
    const QFontMetrics metrics(label->font());
    const int width = std::max(minimumWidth,
                               metrics.horizontalAdvance(text)
                                   + kHorizontalPadding);
    label->setFixedWidth(width);
    return width;
}

static QString kiwiWaterfallRateText(int rate)
{
    return rate <= 0 ? QStringLiteral("Auto") : QString::number(rate);
}

static constexpr int lineDurationToRateSliderValue(int lineDuration)
{
    return std::clamp(lineDuration,
                      WF_LINE_DURATION_MIN_MS,
                      WF_LINE_DURATION_MAX_MS);
}

static constexpr int rateSliderValueToLineDuration(int sliderValue)
{
    return std::clamp(sliderValue,
                      WF_RATE_SLIDER_MIN,
                      WF_RATE_SLIDER_MAX);
}

static_assert(rateSliderValueToLineDuration(1) == 1);
static_assert(rateSliderValueToLineDuration(100) == 100);
static_assert(lineDurationToRateSliderValue(1) == 1);
static_assert(lineDurationToRateSliderValue(100) == 100);

class WaterfallRateSlider : public GuardedSlider {
public:
    explicit WaterfallRateSlider(QWidget* parent = nullptr)
        : GuardedSlider(Qt::Horizontal, parent)
    {
    }

protected:
    void mousePressEvent(QMouseEvent* ev) override
    {
        if (ControlsLock::isLocked()) {
            ev->ignore();
            return;
        }
        if (ev->button() == Qt::LeftButton) {
            setSliderDown(true);
            setValue(valueFromPosition(ev->position().x()));
            showDragValuePopup(ev->globalPosition().toPoint());
            ev->accept();
            return;
        }
        GuardedSlider::mousePressEvent(ev);
    }

    void mouseMoveEvent(QMouseEvent* ev) override
    {
        if (ControlsLock::isLocked()) {
            ev->ignore();
            return;
        }
        if (isSliderDown() && ev->buttons().testFlag(Qt::LeftButton)) {
            setValue(valueFromPosition(ev->position().x()));
            showDragValuePopup(ev->globalPosition().toPoint());
            ev->accept();
            return;
        }
        GuardedSlider::mouseMoveEvent(ev);
    }

    void mouseReleaseEvent(QMouseEvent* ev) override
    {
        if (isSliderDown() && ev->button() == Qt::LeftButton) {
            setValue(valueFromPosition(ev->position().x()));
            setSliderDown(false);
            showDragValuePopup(ev->globalPosition().toPoint());
            if (m_dragValuePopup)
                m_dragValuePopup->linger();
            ev->accept();
            return;
        }
        GuardedSlider::mouseReleaseEvent(ev);
    }

private:
    int valueFromPosition(qreal x) const
    {
        const int span = maximum() - minimum();
        if (span <= 0) {
            return minimum();
        }
        const qreal ratio = std::clamp(x / static_cast<qreal>(std::max(1, width() - 1)),
                                       static_cast<qreal>(0.0),
                                       static_cast<qreal>(1.0));
        return minimum() + static_cast<int>(std::round(ratio * span));
    }
};

static bool isLoopSelectableRxAntenna(const QString& token)
{
    const QString upper = token.trimmed().toUpper();
    return upper == QStringLiteral("ANT1") || upper == QStringLiteral("ANT2");
}

// Band button size (slightly smaller for the grid)
static constexpr int BAND_BTN_W = 48;
static constexpr int BAND_BTN_H = 26;

// Every overlay panel's frame, scoped to the widget's own objectName rather
// than a bare "QWidget { … }" selector. A Qt type selector matches subclasses
// AND descendants, so an unscoped panel sheet paints its own frame onto every
// bare container inside it, and reaches Qt's tooltip QLabel for the panel's
// descendants (#4440, #4444). Takes the widget and sets both the object name
// and the style in one call so the two can't drift apart (a typo in one used
// to silently un-style the panel with no compile error). Routed through
// ThemeManager so the border stays theme-aware instead of pinning the dark
// theme's #304050 literal.
static void applyPanelStyle(QWidget* panel, const QString& objectName)
{
    panel->setObjectName(objectName);
    AetherSDR::ThemeManager::instance().applyStyleSheet(
        panel,
        QStringLiteral("QWidget#%1 { background: rgba(15, 15, 26, 220); "
                       "border: 1px solid {{color.background.2}}; border-radius: 3px; }")
            .arg(objectName));
}

// Transparent, object-name-scoped style for bare containers inside a panel
// (label+control rows, the Display scroll area/viewport/content). Scoped
// because an unscoped "QWidget { … }" cascades onto children and their tooltip
// labels. QWidget# even for the QScrollArea: the name already pins one widget.
// `childRules` styles the row's children through this one call (already scoped).
static void applyTransparentStyle(QWidget* widget, const QString& objectName,
                                  const QString& childRules = {})
{
    widget->setObjectName(objectName);
    widget->setStyleSheet(
        QStringLiteral("QWidget#%1 { background: transparent; border: none; }")
            .arg(objectName)
        + childRules);
}

static const QString kLabelStyle =
    "QLabel { background: transparent; border: none; "
    "color: #8aa8c0; font-size: 10px; font-weight: bold; }";

// kMenuBtnNormal: in the button-style catalogue (ButtonStyles.cpp), "overlay.menu" -- build 776.

// kMenuBtnActive: in the button-style catalogue (ButtonStyles.cpp), "overlay.menu.active" -- build 776.

// ANAN fork build 365 (operator, 13.11: "the labels on the band buttons are
// cut off, to less than the button's width"). The button is 48 px and the
// style set no padding, so it took the application's (wide) button padding
// and the text was left a strip in the middle: three characters fit, "2200"
// and "XVTR" did not. Build 358 took the padding off the transverter buttons
// only. No padding on any band button: the whole width is the label's.
// kBandBtnStyle: in the button-style catalogue (ButtonStyles.cpp), "overlay.band" -- build 776.

// Build 358: a transverter's name on its 48 px button. The inherited button
// padding clipped anything past four characters; without it five fit at
// 11 px bold and six at 10 px.
static const QString kXvtrLongNameStyle = QStringLiteral("QPushButton { font-size: 10px; }");
static QString xvtrNameStyle(const QString& base, const QString& name)
{
    return base + QStringLiteral("QPushButton { padding: 0px; }")
         + (name.size() > 5 ? kXvtrLongNameStyle : QString());
}

// kXvtrBtnStyle: in the button-style catalogue (ButtonStyles.cpp), "overlay.xvtr" -- build 776.

static inline QString colorPickerBtnStyle(const QString& colorHex)
{
    return QStringLiteral("QPushButton { background: %1; border: 1px solid #506070; "
                          "border-radius: 2px; }").arg(colorHex);
}

static QPushButton* makeMenuBtn(const QString& text, QWidget* parent)
{
    auto* btn = new QPushButton(text, parent);
    btn->setFixedSize(BTN_W, BTN_H);
    AetherSDR::ButtonStyles::apply(btn, "overlay.menu");
    return btn;
}

// Band button grid uses shared BandDefs + special entries.
// Index into this array for the grid layout below.
struct BandGridEntry {
    const char* label;
    const char* bandName;  // key for BandSettings (e.g. "20m")
    double freqMhz;
    const char* mode;
};

static constexpr BandGridEntry BAND_GRID[] = {
    {"160",  "160m",  1.900,  "LSB"},   // 0
    {"80",   "80m",   3.800,  "LSB"},   // 1
    {"60",   "60m",   5.357,  "USB"},   // 2
    {"40",   "40m",   7.200,  "LSB"},   // 3
    {"30",   "30m",  10.125,  "DIGU"},  // 4
    {"20",   "20m",  14.225,  "USB"},   // 5
    {"17",   "17m",  18.130,  "USB"},   // 6
    {"15",   "15m",  21.300,  "USB"},   // 7
    {"12",   "12m",  24.950,  "USB"},   // 8
    {"10",   "10m",  28.400,  "USB"},   // 9
    {"6",    "6m",   50.150,  "USB"},   // 10
    {"WWV",  "WWV",  10.000,  "AM"},    // 11
    {"GEN",  "GEN",   0.500,  "AM"},    // 12
    {"2200", "2200m", 0.1375, "CW"},    // 13
    {"630",  "630m",  0.475,  "CW"},    // 14
    {"XVTR", "",      0.0,    ""},      // 15
    // Built-in transverter bands — appended at the end so HF/utility
    // indices stay stable.  Surfaced conditionally via the radio's
    // ModelCapabilities (#695).
    {"4",    "4m",   70.200,  "USB"},   // 16 — FLEX-6500 (Region 1) + FLEX-6700
    {"2",    "2m",  144.200,  "USB"},   // 17 — FLEX-6700
};

// Broad, non-regulatory grouping windows map a frequency that is already
// proven to lie inside the active BandPlanManager to the matching menu key.
// Actual membership and gaps come only from the active regional plan.
struct BandPlanLookup {
    const char* bandName;
    double searchLowMhz;
    double searchHighMhz;
};

static constexpr BandPlanLookup kBandPlanLookup[] = {
    {"2200m", 0.1, 0.2}, {"630m", 0.4, 0.5},
    {"160m", 1.7, 2.1}, {"80m", 3.4, 4.1}, {"60m", 5.2, 5.5},
    {"40m", 6.9, 7.4}, {"30m", 10.0, 10.2}, {"20m", 13.9, 14.5},
    {"17m", 18.0, 18.3}, {"15m", 20.9, 21.6}, {"12m", 24.8, 25.1},
    {"10m", 27.9, 30.0}, {"6m", 49.0, 54.5}, {"4m", 69.0, 71.0},
    {"2m", 143.0, 149.0}, {"1.25m", 221.0, 226.0},
    {"440", 419.0, 451.0}, {"33cm", 901.0, 929.0},
    {"23cm", 1239.0, 1301.0},
};

static QString activePlanBandForFrequency(const BandPlanManager* manager,
                                          double freqMhz)
{
    if (!manager) {
        return QStringLiteral("GEN");
    }

    bool inActivePlan = false;
    for (const BandPlanManager::Segment& segment : manager->segments()) {
        if (freqMhz >= segment.lowMhz && freqMhz <= segment.highMhz) {
            inActivePlan = true;
            break;
        }
    }
    if (!inActivePlan) {
        return QStringLiteral("GEN");
    }

    for (const BandPlanLookup& lookup : kBandPlanLookup) {
        if (freqMhz >= lookup.searchLowMhz && freqMhz <= lookup.searchHighMhz) {
            return QString::fromLatin1(lookup.bandName);
        }
    }
    return QStringLiteral("GEN");
}

// Indices into BAND_GRID for the built-in transverter bands.  Used by
// the conditional VHF row in setXvtrBands().
constexpr int kBandIdxXvtr = 15;
constexpr int kBandIdx4m = 16;
constexpr int kBandIdx2m = 17;

SpectrumOverlayMenu::SpectrumOverlayMenu(QWidget* parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents, false);
    setAttribute(Qt::WA_NoSystemBackground, true);
    // ANAN-100D port (operator, 31.10): an ordinary arrow over the menu
    // buttons and their panels (they used to inherit the panadapter's).
    setCursor(Qt::ArrowCursor);
    setAutoFillBackground(false);

    // Toggle button (arrow)
    m_toggleBtn = new QPushButton(this);
    m_toggleBtn->setFixedSize(BTN_W, BTN_H);
    AetherSDR::ButtonStyles::apply(m_toggleBtn, "overlay.toggle");
    connect(m_toggleBtn, &QPushButton::clicked, this, &SpectrumOverlayMenu::toggle);

    // Menu buttons — Band, ANT, DSP handled specially (sub-panels)
    // `objName` is the automation bridge's handle on each row. Without it the
    // sub-panels behind these buttons (Display, Band, ANT, DAX, Memory) are
    // unreachable from a test: their contents are addressable but nothing can
    // open them, so every control inside reads as "not visible".
    struct BtnDef {
        QString text;
        const char* objName;
        const char* a11y;
        int specialIdx;
        void (SpectrumOverlayMenu::*sig)();
    };
    // QT_TR_NOOP marks each name for lupdate here and tr() translates it at the
    // use site below — tr() on a non-literal extracts nothing.
    const BtnDef defs[] = {
        // 0 — handled separately (signal has panId arg)
        // ANAN fork build 511 (operator, 19.11): "+RX" is "SubRX" -- the sub
        // receiver (A' / B') of this panadapter's receiver, on / off. The
        // signal keeps its name; MainWindow decides by the radio.
        {"SubRX",   "panMenuAddRxBtn",    QT_TR_NOOP("Sub receiver"),        -1, nullptr},
        // ANAN fork build 1238 (operator, 01.01): +TNF back.
        {"+TNF",    "panMenuAddTnfBtn",   QT_TR_NOOP("Add notch filter"),    -1, nullptr},
        // ANAN-100D port (operator, 03.11): the Wideband Monitor moved here
        // from Tools, under +RX.
        {"WB",      "panMenuWidebandBtn", QT_TR_NOOP("Wideband Monitor"),    -1, &SpectrumOverlayMenu::widebandClicked},
        {"Band",    "panMenuBandBtn",     QT_TR_NOOP("Band panel"),           0, nullptr},
        {"ANT",     "panMenuAntBtn",      QT_TR_NOOP("Antenna panel"),        1, nullptr},
        {"Display", "panMenuDisplayBtn",  QT_TR_NOOP("Display panel"),        4, nullptr},
        {"Memory",  "panMenuMemoryBtn",   QT_TR_NOOP("Memory panel"),         5, nullptr},
        // Add Memory lives at the top of MemoryBrowsePanel, outside the scrolling rows.
        {"DAX",     "panMenuDaxBtn",      QT_TR_NOOP("DAX panel"),            3, nullptr},
    };

    for (const auto& def : defs) {
        auto* btn = makeMenuBtn(def.text, this);
        btn->setObjectName(QString::fromLatin1(def.objName));
        btn->setAccessibleName(tr(def.a11y));
        if (def.specialIdx == 0)
            connect(btn, &QPushButton::clicked, this, &SpectrumOverlayMenu::toggleBandPanel);
        else if (def.specialIdx == 1)
            connect(btn, &QPushButton::clicked, this, &SpectrumOverlayMenu::toggleAntPanel);
        else if (def.specialIdx == 3)
            connect(btn, &QPushButton::clicked, this, &SpectrumOverlayMenu::toggleDaxPanel);
        else if (def.specialIdx == 4)
            connect(btn, &QPushButton::clicked, this, &SpectrumOverlayMenu::toggleDisplayPanel);
        else if (def.specialIdx == 5)
            connect(btn, &QPushButton::clicked, this, &SpectrumOverlayMenu::toggleMemoryPanel);
        else if (def.text == "SubRX")
            connect(btn, &QPushButton::clicked, this, [this]() { emit addRxClicked(m_panId); });
        else if (def.text == "+TNF")   // build 1238
            connect(btn, &QPushButton::clicked, this, [this]() { emit addTnfClicked(m_panId); });
        else if (def.sig)
            connect(btn, &QPushButton::clicked, this, def.sig);
        m_menuBtns.append(btn);
    }

    // Menu button tooltips
    if (m_menuBtns.size() >= 8) {   // build 1238: +TNF
        m_menuBtns[kBtnAddRx]->setToolTip("Sub receiver of this panadapter's receiver (A' / B'): on / off.\n"
                                          "Receivers C and D have none.");
        m_menuBtns[kBtnAddTnf]->setToolTip("Add a notch filter in the middle of the receiver's passband.\n"
                                           "Drag it onto the carrier; drag its edge for the width;\n"
                                           "right-click it for the width menu or to remove it.");
        m_menuBtns[kBtnWideband]->setToolTip("Wideband Monitor: the radio's ADC spectrum, 0 - 61.44 MHz.");
        m_menuBtns[kBtnBand]->setToolTip("Open band selector.");
        m_menuBtns[kBtnAnt]->setToolTip("Open antenna and RF gain controls.");
        m_menuBtns[kBtnDisplay]->setToolTip("Open panadapter and waterfall display settings.");
        m_menuBtns[kBtnMemoryBrowse]->setToolTip("Browse saved memories for quick recall.");
        m_menuBtns[kBtnDax]->setToolTip("Open DAX audio routing channel selector.");
    }

    m_swlShown = BandSettings::swlEnabled();   // build 950
    buildBandPanel();
    buildAntPanel();
    buildDaxPanel();
    buildDisplayPanel();
    buildMemoryPanel();

    m_wheelGuard = new SpectrumOverlayWheelGuard(this);
    m_wheelGuard->setDisplayScrollArea(m_displayScroll);
    m_wheelGuard->guardTree(
        this, SpectrumOverlayWheelGuard::BoundaryMode::Consume);
    m_wheelGuard->guardTree(
        m_bandPanel, SpectrumOverlayWheelGuard::BoundaryMode::Consume);
    m_wheelGuard->guardTree(
        m_antPanel, SpectrumOverlayWheelGuard::BoundaryMode::Consume);
    m_wheelGuard->guardTree(
        m_daxPanel, SpectrumOverlayWheelGuard::BoundaryMode::Consume);
    m_wheelGuard->guardTree(
        m_displayPanel,
        SpectrumOverlayWheelGuard::BoundaryMode::ScrollDisplay);
    m_wheelGuard->guardTree(
        m_memoryPanel, SpectrumOverlayWheelGuard::BoundaryMode::Consume);

    // The panel can be opened before the panadapter reaches its restored
    // height. Re-clamp it whenever that host subsequently resizes so the
    // QScrollArea retains a real scroll range instead of extending off-screen.
    if (parentWidget()) {
        parentWidget()->installEventFilter(this);
    }

    // Mouse presses on panel backgrounds must not fall through to the
    // spectrum. Wheel ownership is handled for every descendant above.
    for (auto* panel : {m_bandPanel, m_antPanel, m_daxPanel, m_displayPanel,
                        static_cast<QWidget*>(m_memoryPanel)})
        if (panel) panel->installEventFilter(this);

    // Build 249 (operator, 10.11): the first click outside an open Band /
    // ANT / Display / Memory (or DAX, XVTR) panel only closes it -- the click
    // does not reach whatever lies below. Seen at the application level (see
    // closeSubPanelsOnOutsidePress). The WB window has its own closing.
    qApp->installEventFilter(this);

    updateLayout();

    // Inspector coverage — every button + sub-panel inside the overlay
    // menu paints via applyStyleSheet, so child widgets are tracked
    // individually.  Declare the same token set on the overlay menu
    // itself so an Inspect-mode click on the menu's empty area (or its
    // toggle arrow / row dividers) still surfaces a useful hit-list
    // rather than falling through to the SpectrumWidget catch-all.
    AetherSDR::ThemeManager::instance().declareWidgetTokens(this, QStringList{
        "color.background.0", "color.background.1",
        "color.text.primary", "color.text.label",
        "color.accent", "color.accent.bright", "color.accent.dim",
        "color.border.subtle", "color.border.strong",
    });
}

void SpectrumOverlayMenu::raiseAll()
{
    raise();
    if (m_bandPanel)    m_bandPanel->raise();
    if (m_xvtrPanel)    m_xvtrPanel->raise();
    if (m_antPanel)     m_antPanel->raise();
    if (m_daxPanel)     m_daxPanel->raise();
    if (m_displayPanel) m_displayPanel->raise();
    if (m_memoryPanel)  m_memoryPanel->raise();
}

void SpectrumOverlayMenu::setMemories(const QMap<int, MemoryEntry>& memories, bool writable)
{
    if (m_memoryPanel) {
        m_memoryPanel->setMemories(memories);
        m_memoryPanel->setWritable(writable);
    }
}

// ── Band sub-panel ────────────────────────────────────────────────────────────

void SpectrumOverlayMenu::buildBandPanel()
{
    m_bandPanel = new QWidget(parentWidget());
    m_bandPanel->setCursor(Qt::ArrowCursor);   // ANAN-100D port: arrow, not the pan's cursor
    applyPanelStyle(m_bandPanel, QStringLiteral("bandPanel"));
    m_bandPanel->hide();

    auto* grid = new QGridLayout(m_bandPanel);
    grid->setContentsMargins(2, 2, 2, 2);
    grid->setSpacing(2);

    m_bandButtons.clear();
    m_bandBtnFreqs.clear();
    m_lastHighlightedBand.clear();
    m_swlToggleBtn = nullptr;   // build 950
    m_bandSwlOnly.clear();

    // Build 950: the broadcast bands' rows go between the bands and WWV / GEN
    // (rows 4 and 5 move down past them); they show on the SWL page only.
    const int swlRows = addSwlBandButtons(grid, 4);

    constexpr int layout[][3] = {
        {0, 1, 2},      // 160, 80, 60
        {3, 4, 5},      // 40, 30, 20
        {6, 7, 8},      // 17, 15, 12
        {9, 10, -1},    // 10, 6
        {11, 12, -1},   // WWV, GEN
        {13, 14, 15},   // 2200, 630, XVTR
    };

    for (int row = 0; row < 6; ++row) {
        const int gridRow = row < 4 ? row : row + swlRows;   // build 950
        for (int col = 0; col < 3; ++col) {
            int idx = layout[row][col];
            if (idx < 0) {
                // Build 950: the SWL / HF button in WWV / GEN's empty cell.
                if (row == 4 && col == 2 && m_swlShown)
                    grid->addWidget(makeSwlToggleButton(), gridRow, col);
                continue;
            }

            auto* btn = new QPushButton(BAND_GRID[idx].label, m_bandPanel);
            btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
            AetherSDR::ButtonStyles::apply(btn, "overlay.band");

            QString bandName = QString::fromLatin1(BAND_GRID[idx].bandName);
            double freq = BAND_GRID[idx].freqMhz;
            QString mode = QString::fromLatin1(BAND_GRID[idx].mode);
            if (idx == 15) {
                // XVTR button → open Radio Setup XVTR tab (#571)
                connect(btn, &QPushButton::clicked, this, [this]() {
                    hideAllSubPanels();
                    emit xvtrSetupRequested();
                });
            } else if (bandName.isEmpty()) {
                btn->setEnabled(false);
            } else {
                btn->setCheckable(true);
                connect(btn, &QPushButton::clicked, this, [this, bandName, freq, mode]() {
                    bandButtonClicked(bandName, freq, mode);   // build 1011
                });
                m_bandBtnFreqs.append({btn, freq});
                m_bandButtons.append({btn, bandName});
                if (bandName == QLatin1String("GEN"))
                    btn->setProperty("swlPageKeeps", true);   // build 950
            }

            grid->addWidget(btn, gridRow, col);
        }
    }

    applySwlPage();   // build 950
    applyTuningRangeToBandButtons();
    updateActiveBandHighlight();
    m_bandPanel->adjustSize();
}

// ── Build 950: the SWL page of the band panel ─────────────────────────────
// Operator, 1.12: "a Show SWL Button box in Title Bar. Ticked, an SWL button
// appears in the band section and in the Band applet, its label yellow. A
// click replaces the band buttons with the broadcast bands' and the button
// reads HF. The transverter and other buttons hide, except GEN. The bands as
// Thetis has them. They are full bands: everything a band keeps is kept for
// them, except the transmit parameters. HF brings the buttons back."
// Both pages live in the one grid; the page not shown is hidden (a grid row
// with nothing visible takes no room), so the panel keeps its width.

int SpectrumOverlayMenu::addSwlBandButtons(QGridLayout* grid, int row)
{
    if (!m_swlShown || !m_bandPanel || !grid)
        return 0;
    for (int i = 0; i < kSwlBandCount; ++i) {
        const BandDef& d = kSwlBands[i];
        const QString bandName = QString::fromLatin1(d.name);
        QString label = bandName;
        if (label.endsWith(QLatin1Char('m')))
            label.chop(1);
        auto* btn = new QPushButton(label, m_bandPanel);
        btn->setObjectName(QStringLiteral("overlayBandSwl_") + bandName);
        btn->setAccessibleName(QStringLiteral("Broadcast band ") + bandName);
        btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
        AetherSDR::ButtonStyles::apply(btn, "overlay.band");
        btn->setCheckable(true);
        const double freq = d.defaultFreqMhz;
        const QString mode = QString::fromLatin1(d.defaultMode);
        connect(btn, &QPushButton::clicked, this, [this, bandName, freq, mode]() {
            bandButtonClicked(bandName, freq, mode);   // build 1011
        });
        m_bandBtnFreqs.append({btn, freq});
        m_bandButtons.append({btn, bandName});
        m_bandSwlOnly.append(btn);
        grid->addWidget(btn, row + i / 3, i % 3);
    }
    return (kSwlBandCount + 2) / 3;
}

QPushButton* SpectrumOverlayMenu::makeSwlToggleButton()
{
    auto* btn = new QPushButton(QStringLiteral("SWL"), m_bandPanel);
    btn->setObjectName(QStringLiteral("overlayBandSwlToggle"));
    btn->setAccessibleName(QStringLiteral("Broadcast bands / amateur bands"));
    btn->setToolTip(QStringLiteral("SWL: the broadcast bands. HF: back to the band buttons."));
    btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
    // The band button's style, the label yellow (not checkable: no lit state).
    ThemeManager::instance().applyStyleSheet(
        btn, AetherSDR::ButtonStyles::sheet("overlay.band")
                 + QStringLiteral("QPushButton { color: #ffd740; }"));
    connect(btn, &QPushButton::clicked, this, [this]() {
        m_swlPage = !m_swlPage;
        applySwlPage();
        updateActiveBandHighlight();
    });
    m_swlToggleBtn = btn;
    return btn;
}

void SpectrumOverlayMenu::applySwlPage()
{
    if (!m_bandPanel)
        return;
    const bool swl = m_swlShown && m_swlPage && m_swlToggleBtn;
    const QList<QPushButton*> buttons =
        m_bandPanel->findChildren<QPushButton*>(QString(), Qt::FindDirectChildrenOnly);
    for (QPushButton* b : buttons) {
        if (!b || b == m_swlToggleBtn || b->property("swlPageKeeps").toBool())
            continue;
        const bool swlOnly = m_bandSwlOnly.contains(b);
        b->setVisible(swlOnly ? swl : !swl);
    }
    if (m_swlToggleBtn)
        m_swlToggleBtn->setText(swl ? QStringLiteral("HF") : QStringLiteral("SWL"));
    m_bandPanel->adjustSize();
}

void SpectrumOverlayMenu::setSwlButtonShown(bool on)
{
    if (m_swlShown == on)
        return;
    m_swlShown = on;
    if (!on)
        m_swlPage = false;
    // The full rebuild (as a capability change does).
    setXvtrBands(m_lastXvtrBands);
}

// ── ANT sub-panel ─────────────────────────────────────────────────────────────

void SpectrumOverlayMenu::buildAntPanel()
{
    m_antPanel = new QWidget(parentWidget());
    m_antPanel->setCursor(Qt::ArrowCursor);   // ANAN-100D port: arrow, not the pan's cursor
    applyPanelStyle(m_antPanel, QStringLiteral("antPanel"));
    m_antPanel->hide();

    auto* vbox = new QVBoxLayout(m_antPanel);
    vbox->setContentsMargins(6, 6, 6, 6);
    vbox->setSpacing(4);

    constexpr int kLabelW = 48;
    constexpr int kValueW = 20;

    // RX ANT row
    auto* antRow = new QHBoxLayout;
    antRow->setSpacing(4);
    auto* antLabel = new QLabel("RX ANT:");
    antLabel->setStyleSheet(kLabelStyle);
    antLabel->setFixedWidth(kLabelW);
    antRow->addWidget(antLabel);
    m_rxAntLabel = antLabel;
    m_rxAntCmb = new GuardedComboBox;
    AetherSDR::applyComboStyle(m_rxAntCmb);
    antRow->addWidget(m_rxAntCmb, 1);
    vbox->addLayout(antRow);

    // ANAN-100D port: Alex antenna relays. RX ANT picks what feeds ADC1 (ADC2
    // has its own RX2 input, so a receiver on ADC2 cannot choose); TX ANT is
    // switched in on PTT. Stored as "AnanRxAnt" / "AnanTxAnt" (0..2) and
    // pushed to the radio by Hl2Backend's ANAN timer. Shown instead of the
    // Flex combo above when the radio is an ANAN (attenuator mode).
    {
        m_ananAntRows = new QWidget(m_antPanel);
        applyTransparentStyle(m_ananAntRows, QStringLiteral("ananAntRows"));
        auto* rows = new QVBoxLayout(m_ananAntRows);
        rows->setContentsMargins(0, 0, 0, 0);
        rows->setSpacing(4);
        // antBtnStyle: in the button-style catalogue (ButtonStyles.cpp), "overlay.ant" -- build 777.
        for (int line = 0; line < 2; ++line) {
            const bool tx = line == 1;
            auto* row = new QHBoxLayout;
            row->setSpacing(4);
            auto* lbl = new QLabel(tx ? QStringLiteral("TX ANT:") : QStringLiteral("RX ANT:"));
            lbl->setStyleSheet(kLabelStyle);
            lbl->setFixedWidth(kLabelW);
            row->addWidget(lbl);
            const QString key = tx ? QStringLiteral("AnanTxAnt") : QStringLiteral("AnanRxAnt");
            for (int a = 0; a < 3; ++a) {
                auto* btn = new QPushButton(QStringLiteral("ANT%1").arg(a + 1));
                btn->setObjectName(QStringLiteral("anan%1Ant%2Btn")
                                       .arg(tx ? QStringLiteral("Tx") : QStringLiteral("Rx"))
                                       .arg(a + 1));
                btn->setAccessibleName(QStringLiteral("%1 antenna %2")
                                           .arg(tx ? QStringLiteral("Transmit")
                                                   : QStringLiteral("Receive"))
                                           .arg(a + 1));
                btn->setCheckable(true);
                btn->setMinimumHeight(18);
                // Equal thirds whatever the antenna name; long names elide.
                btn->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
                AetherSDR::ButtonStyles::apply(btn, "overlay.ant");
                btn->setToolTip(tx ? QStringLiteral("Antenna used while transmitting")
                                   : QStringLiteral("Antenna feeding ADC1"));
                connect(btn, &QPushButton::clicked, this, [this, key, a] {
                    AppSettings::instance().setValue(key, a);
                    AppSettings::instance().save();
                    syncAnanAntennas();
                });
                (tx ? m_ananTxAntBtn : m_ananRxAntBtn)[a] = btn;
                row->addWidget(btn, 1);
            }
            rows->addLayout(row);
        }
        // ANAN-100D port: LNA -- the Alex preamp bit, stored as "AnanLna" and
        // pushed by Hl2Backend's ANAN timer like the antennas.
        {
            auto* row = new QHBoxLayout;
            row->setSpacing(4);
            // No "LNA:" label (operator, 31.10): the button itself sits in
            // the label column, so RF delay fits beside it.
            m_ananLnaBtn = new QPushButton(QStringLiteral("LNA"));
            m_ananLnaBtn->setObjectName(QStringLiteral("ananLnaBtn"));
            m_ananLnaBtn->setAccessibleName(QStringLiteral("Receive preamplifier"));
            m_ananLnaBtn->setCheckable(true);
            m_ananLnaBtn->setFixedSize(kLabelW, 18);   // in the label column
            AetherSDR::ButtonStyles::apply(m_ananLnaBtn, "overlay.ant");
            m_ananLnaBtn->setToolTip(QStringLiteral(
                "Receive preamplifier (Alex \"6M Preamp\" bit)"));
            m_ananLnaBtn->setChecked(
                AppSettings::instance().value(QStringLiteral("AnanLna"), false).toBool());
            connect(m_ananLnaBtn, &QPushButton::toggled, this, [](bool on) {
                AppSettings::instance().setValue(QStringLiteral("AnanLna"), on);
                AppSettings::instance().save();
            });
            row->addWidget(m_ananLnaBtn);
            // ANAN-100D port (operator, 31.10): RF Delay -- the transmitter's
            // readiness delay (Transmitter Specific byte 13, all modes; the
            // voice starts exactly this long after the key). A set-once
            // setting: up/down arrows, 1 ms per click, 1..255 ms.
            // LNA compact at the left; the label and the field take the rest.
            auto* dlbl = new QLabel(QStringLiteral("RF delay"));
            dlbl->setStyleSheet(kLabelStyle);
            dlbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            row->addWidget(dlbl, 1);
            auto* delay = new QSpinBox;
            delay->setObjectName(QStringLiteral("ananRfDelaySpin"));
            delay->setRange(1, 255);
            delay->setSingleStep(1);
            delay->setSuffix(QStringLiteral(" ms"));
            delay->setFixedSize(58, 18);   // "255 ms" + the steppers
            delay->setAlignment(Qt::AlignCenter);
            delay->setAccessibleName(QStringLiteral("RF delay"));
            delay->setToolTip(QStringLiteral(
                "Transmitter readiness delay before RF (T/R relays), 1..255 ms. "
                "Voice modulation starts after exactly this delay."));
            // A styled spin box draws its steppers from the sheet or not at
            // all (they were invisible): a column of two painted triangles.
            {
                const QColor ink(0xc8, 0xd8, 0xe8);
                auto arrow = [&ink](const QString& name, bool up) {
                    return themedImagePath(QStringLiteral("spin-arrows"), name,
                                           QStringLiteral("c8d8e8"), QSize(8, 5), 1,
                                           [ink, up](QPainter& p) {
                        p.setRenderHint(QPainter::Antialiasing);
                        p.setPen(Qt::NoPen);
                        p.setBrush(ink);
                        const QPointF upTri[] = {{0, 5}, {8, 5}, {4, 0}};
                        const QPointF downTri[] = {{0, 0}, {8, 0}, {4, 5}};
                        p.drawPolygon(up ? upTri : downTri, 3);
                    });
                };
                const QString up = arrow(QStringLiteral("up"), true);
                const QString down = arrow(QStringLiteral("down"), false);
                delay->setStyleSheet(QStringLiteral(
                    "QSpinBox { background: #0a0a18; color: #c8d8e8; border: 1px solid #2a3a4a;"
                    " border-radius: 2px; font-size: 10px; padding: 0px 16px 0px 2px; }"
                    "QSpinBox:hover { border-color: #00b4d8; }"
                    "QSpinBox::up-button, QSpinBox::down-button { subcontrol-origin: border;"
                    " width: 14px; border: none; border-left: 1px solid #2a3a4a; background: #1a2a3a; }"
                    "QSpinBox::up-button { subcontrol-position: top right; }"
                    "QSpinBox::down-button { subcontrol-position: bottom right; }"
                    "QSpinBox::up-button:hover, QSpinBox::down-button:hover { background: #204060; }"
                    "QSpinBox::up-arrow { image: url(\"%1\"); width: 8px; height: 5px; }"
                    "QSpinBox::down-arrow { image: url(\"%2\"); width: 8px; height: 5px; }")
                    .arg(up, down));
            }
            m_ananRfDelay = delay;   // build 437: syncAttOwnership keeps it in step
            delay->setValue(std::clamp(
                AppSettings::instance().value(QStringLiteral("AnanRfDelayMs"), 25).toInt(), 1, 255));
            connect(delay, QOverload<int>::of(&QSpinBox::valueChanged), this, [](int v) {
                AppSettings::instance().setValue(QStringLiteral("AnanRfDelayMs"), v);
                AppSettings::instance().save();
            });
            row->addWidget(delay, 1);
            rows->addLayout(row);
        }
        m_ananAntRows->setVisible(false);
        vbox->addWidget(m_ananAntRows);
        syncAnanAntennas();
    }

    connect(m_rxAntCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int index) {
        if (m_updatingFromModel || index < 0)
            return;
        QString ant = m_rxAntCmb->itemData(index).toString();
        if (ant.isEmpty())
            ant = m_rxAntCmb->itemText(index);
        if (ant.isEmpty())
            return;
        SliceModel* targetSlice =
            antennaTargetSliceForPan(m_radioModel, m_slice, m_panId);
        // A radio port the radio never published (the invented ANT1/ANT2
        // placeholder, refreshAntennaCombo()) with no Kiwi receiver on offer:
        // refuse visibly and put the combo back, rather than moving the label
        // while nothing moves (AntennaChoiceGate.h).
        {
            const bool connected = m_radioModel && m_radioModel->isConnected();
            const bool published =
                (targetSlice && !targetSlice->rxAntennaList().isEmpty())
                || (m_radioModel && !m_radioModel->antennaList().isEmpty());
            const bool virtualAntennas = false;  // KiwiSDR removed (ANAN-100D port)
            if (rxAntennaChoiceRefused(connected, published, virtualAntennas)) {
                emit antennaChoiceRefused(false);
                // Queued: this runs inside the combo's own index signal, and
                // the refresh clears and refills that combo.
                QMetaObject::invokeMethod(this, [this] { refreshAntennaCombo(); },
                                          Qt::QueuedConnection);
                return;
            }
        }
        const QPointer<SpectrumOverlayMenu> alive(this);
        const QPointer<RadioModel> radio(m_radioModel);
        if (!radio) { return; }
        const QPointer<PanadapterModel> pan(radio->panadapter(m_panId));
        const QPointer<SliceModel> originalSlice(targetSlice);
        const RadioControlSession session = radio->controlSession();
        if (targetSlice) {
            emit flexRxAntennaSelected(targetSlice->sliceId());
        }
        if (!alive || !radio || radio->controlSession() != session) { return; }
        const std::optional<PanControl> control = radio->backendCapabilities().panControl;
        if (!m_panId.isEmpty() && control && control->supports(PanControlField::ReceiveAntenna)) {
            // Flex assigns receive antenna on the panadapter.  SliceModel's
            // command targets a different object and was never equivalent.
            // The empty-id check is not decoration: a pan applet exists before
            // the radio hands back its id, and without it a click landing in
            // that window puts `display pan set  rxant=ANT1` — no id, double
            // space — on the wire. Same defect the clone path hit in #4881.
            radio->requestPanControl(pan,
                {PanControlField::ReceiveAntenna, ant});
        } else if (originalSlice && radio->slice(originalSlice->sliceId()) == originalSlice) {
            originalSlice->setRxAntenna(ant);
        }
        if (alive) { updateLoopButtonVisibility(); }
    });

    // Loop row — SmartSDR exposes this directly below RX ANT on models
    // with RX loop hardware (FLEX-6500 LoopA, FLEX-6700 LoopA/LoopB).
    // loopBtnStyle: in the button-style catalogue (ButtonStyles.cpp), "overlay.loop" -- build 777.
    m_loopRow = new QWidget(m_antPanel);
    applyTransparentStyle(m_loopRow, QStringLiteral("loopRow"));
    auto* loopRow = new QHBoxLayout(m_loopRow);
    loopRow->setContentsMargins(0, 0, 0, 0);
    loopRow->setSpacing(4);
    auto* loopLabel = new QLabel("Loop:");
    loopLabel->setStyleSheet(kLabelStyle);
    loopLabel->setFixedWidth(kLabelW);
    loopRow->addWidget(loopLabel);
    m_loopABtn = new QPushButton("LoopA");
    m_loopABtn->setCheckable(true);
    m_loopABtn->setMinimumHeight(22);
    AetherSDR::ButtonStyles::apply(m_loopABtn, "overlay.loop");
    loopRow->addWidget(m_loopABtn, 1);
    m_loopBBtn = new QPushButton("LoopB");
    m_loopBBtn->setCheckable(true);
    m_loopBBtn->setMinimumHeight(22);
    AetherSDR::ButtonStyles::apply(m_loopBBtn, "overlay.loop");
    loopRow->addWidget(m_loopBBtn, 1);
    vbox->addWidget(m_loopRow);

    connect(m_loopABtn, &QPushButton::toggled, this, [this](bool on) {
        if (m_updatingFromModel)
            return;
        if (on && !isLoopSelectableRxAntenna(currentRxAntennaToken())) {
            QSignalBlocker blocker(m_loopABtn);
            m_loopABtn->setChecked(false);
            return;
        }
        if (on && m_loopBBtn && m_loopBBtn->isChecked()) {
            QSignalBlocker blocker(m_loopBBtn);
            m_loopBBtn->setChecked(false);
            emit loopBToggled(false);
        }
        emit loopAToggled(on);
    });
    connect(m_loopBBtn, &QPushButton::toggled, this, [this](bool on) {
        if (m_updatingFromModel)
            return;
        if (on && !isLoopSelectableRxAntenna(currentRxAntennaToken())) {
            QSignalBlocker blocker(m_loopBBtn);
            m_loopBBtn->setChecked(false);
            return;
        }
        if (on && m_loopABtn && m_loopABtn->isChecked()) {
            QSignalBlocker blocker(m_loopABtn);
            m_loopABtn->setChecked(false);
            emit loopAToggled(false);
        }
        emit loopBToggled(on);
    });

    // RF Gain row
    auto* gainRow = new QHBoxLayout;
    gainRow->setSpacing(4);
    auto* gainLabel = new QLabel("RF Gain:");
    gainLabel->setStyleSheet(kLabelStyle);
    // ANAN-100D port: "ATT:" / "Floor:" need less than kLabelW; the room goes
    // to the sliders in the narrower (200 px) panel.
    gainLabel->setFixedWidth(34);
    gainRow->addWidget(gainLabel);
    // ANAN-100D port: retitled "ATT" when the backend's range is an
    // attenuator (see setRfGainRange()).
    m_rfGainCaption = gainLabel;
    m_rfGainSlider = new GuardedSlider(Qt::Horizontal);
    m_rfGainSlider->setObjectName(QStringLiteral("antennaRfGainSlider"));
    m_rfGainSlider->setAccessibleName(QStringLiteral("RF gain"));
    m_rfGainSlider->setRange(-8, 32);
    m_rfGainSlider->setSingleStep(8);
    m_rfGainSlider->setPageStep(8);
    m_rfGainSlider->setTickInterval(8);
    m_rfGainSlider->setTickPosition(QSlider::TicksBelow);
    applyPrimarySliderStyle(m_rfGainSlider);
    m_rfGainSlider->setToolTip("RF Gain: −8 to +32 dB (8 dB steps)\n"
                               "Step size is determined by radio hardware.");
    // ANAN-100D port: the slider takes all the room left by the label,
    // readout and AUTO (no minimum width: one wider than the space ran under
    // the AUTO button).
    gainRow->addWidget(m_rfGainSlider, 1);
    m_rfGainLabel = new QLabel("0 dB");
    m_rfGainLabel->setStyleSheet(kLabelStyle);
    m_rfGainLabel->setFixedWidth(36);
    m_rfGainLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    gainRow->addWidget(m_rfGainLabel);
    // Automatic receive gain, beside the slider it drives: when ticked the slider
    // becomes the ceiling and shows the effective gain read-only (see
    // applyAutoRfGainToSlider). Hidden until a backend offers IAutoRfGainControl.
    // ANAN-100D port: a lit toggle button instead of a checkbox.
    // 1.5x smaller than the first version (44x22 -> 30x15). Zero padding and
    // 9 px text: the inherited button padding is what clipped "AUTO".
    m_autoRfGainCheck = new QPushButton(QStringLiteral("AUTO"));
    m_autoRfGainCheck->setCheckable(true);
    m_autoRfGainCheck->setFixedSize(30, 15);
    AetherSDR::ButtonStyles::apply(m_autoRfGainCheck, "overlay2.auto.rf.gain.check");
    m_autoRfGainCheck->setObjectName(QStringLiteral("antennaAutoRfGainCheck"));
    m_autoRfGainCheck->setAccessibleName(QStringLiteral("Automatic RF gain"));
    // NO STYLESHEET HERE, deliberately. kLabelStyle selects `QLabel`, and a
    // QCheckBox is not one -- the rule that used to sit here matched nothing
    // and styled nothing, while still counting against the hardcoded-colour
    // ratchet, which tracks setStyleSheet CALL SITES rather than colours.
    // Making this box match the labels beside it needs either a new call site
    // (which the ratchet refuses) or a rule on an ancestor -- and the ancestors
    // here are scoped `QWidget#name` on purpose, for the reason
    // applyTransparentStyle documents. Left to the theme.
    m_autoRfGainCheck->setToolTip(autoRfGainHelpToolTip());
    m_autoRfGainCheck->setVisible(false);
    gainRow->addWidget(m_autoRfGainCheck);
    vbox->addLayout(gainRow);

    // ANAN-100D port (06.11): the AUTO attenuator's margin -- how many dB the
    // band noise is held above the receiver's own noise (both in dBm / 500 Hz
    // at the ADC, Hl2Backend::ananNoiseLineStep). Shown only when the RF gain
    // control is an attenuator (setRfGainRange()); read by the backend from
    // the same AppSettings key.
    m_attTargetRow = new QWidget(m_antPanel);
    applyTransparentStyle(m_attTargetRow, QStringLiteral("attTargetRow"));
    auto* targetRow = new QHBoxLayout(m_attTargetRow);
    targetRow->setContentsMargins(0, 0, 0, 0);
    targetRow->setSpacing(4);
    // Build 295: the AUTO attenuator's target -- the noise floor, absolute.
    auto* targetLabel = new QLabel(QStringLiteral("NF"));
    targetLabel->setStyleSheet(kLabelStyle);
    targetLabel->setFixedWidth(34);
    targetRow->addWidget(targetLabel);
    m_attTargetSlider = new GuardedSlider(Qt::Horizontal);
    m_attTargetSlider->setObjectName(QStringLiteral("antennaAttTargetSlider"));
    m_attTargetSlider->setAccessibleName(QStringLiteral("AUTO attenuator noise floor target"));
    m_attTargetSlider->setRange(AetherSDR::anan::AnanUiState::kAutoAttTargetMinDbm,
                                AetherSDR::anan::AnanUiState::kAutoAttTargetMaxDbm);
    m_attTargetSlider->setSingleStep(1);
    m_attTargetSlider->setPageStep(5);
    applyPrimarySliderStyle(m_attTargetSlider);
    m_attTargetSlider->setToolTip(attMarginToolTip());
    const int savedTarget = std::clamp(
        AppSettings::instance()
            .value(AetherSDR::anan::AnanUiState::autoAttTargetKey(0),
                   AetherSDR::anan::AnanUiState::kAutoAttTargetDefaultDbm).toInt(),
        AetherSDR::anan::AnanUiState::kAutoAttTargetMinDbm,
        AetherSDR::anan::AnanUiState::kAutoAttTargetMaxDbm);
    m_attTargetSlider->setValue(savedTarget);
    targetRow->addWidget(m_attTargetSlider, 1);
    auto* targetValue = new QLabel(QStringLiteral("%1 dBm").arg(savedTarget));
    targetValue->setStyleSheet(kLabelStyle);
    targetValue->setFixedWidth(56);
    targetValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    targetRow->addWidget(targetValue);
    m_attTargetValue = targetValue;
    connect(m_attTargetSlider, &QSlider::valueChanged, this, [this, targetValue](int v) {
        targetValue->setText(QStringLiteral("%1 dBm").arg(v));
        AppSettings::instance().setValue(
            AetherSDR::anan::AnanUiState::autoAttTargetKey(m_attRx < 0 ? 0 : m_attRx), v);
    });
    connect(m_attTargetSlider, &QSlider::sliderReleased, this,
            [] { AppSettings::instance().save(); });
    // ANAN-100D port: follow which receiver this pan shows and whether it owns
    // its ADC's attenuator (AnanUiState, written by the backend). A receiver
    // that shares RX1's ADC has its ATT / AUTO / Floor read-only.
    auto* attPoll = new QTimer(this);
    attPoll->setInterval(300);
    connect(attPoll, &QTimer::timeout, this, [this] { syncAttOwnership(); });
    attPoll->start();
    m_attTargetRow->setVisible(false);
    vbox->addWidget(m_attTargetRow);

    // ANAN-100D port: which ADC feeds each receiver (ANAN-100D has two:
    // ADC1 = RX1 input, ADC2 = RX2 input). Read by Hl2Backend from AppSettings
    // ("AnanRx1Adc" / "AnanRx2Adc", 0 = ADC1, 1 = ADC2). Shown with the ATT rows.
    m_adcRow = new QWidget(m_antPanel);
    applyTransparentStyle(m_adcRow, QStringLiteral("adcRow"));
    auto* adcRow = new QHBoxLayout(m_adcRow);
    adcRow->setContentsMargins(0, 0, 0, 0);
    adcRow->setSpacing(4);
    // adcBtnStyle: in the button-style catalogue (ButtonStyles.cpp), "overlay.adc" -- build 777.
    // Build 437 (operator, 15.11: "each receiver's ANT menu sets the ADC of
    // every receiver -- that is wrong; only the one of the receiver whose menu
    // it is"): one label RXn: and one ADC button, for this pan's receiver
    // (AnanUiState::rxForPan; syncAttOwnership keeps them current).
    m_adcLabel = new QLabel(QStringLiteral("RX1:"));
    m_adcLabel->setStyleSheet(kLabelStyle);
    adcRow->addWidget(m_adcLabel);
    m_adcBtn = new QPushButton;
    m_adcBtn->setObjectName(QStringLiteral("antennaRxAdcBtn"));
    m_adcBtn->setAccessibleName(QStringLiteral("Receiver ADC"));
    m_adcBtn->setMinimumHeight(18);
    AetherSDR::ButtonStyles::apply(m_adcBtn, "overlay.adc");
    m_adcBtn->setToolTip(QStringLiteral("ADC feeding this receiver; click to switch ADC1 / ADC2"));
    m_adcBtn->setText(QStringLiteral("ADC1"));
    connect(m_adcBtn, &QPushButton::clicked, this, [this] {
        const int rx = AetherSDR::anan::AnanUiState::instance().rxForPan(m_panId);
        if (rx < 0 || rx > 1)
            return;
        const QString key = rx == 0 ? QStringLiteral("AnanRx1Adc") : QStringLiteral("AnanRx2Adc");
        const int next = AppSettings::instance().value(key, 0).toInt() == 0 ? 1 : 0;
        AppSettings::instance().setValue(key, next);
        AppSettings::instance().save();
        m_adcBtn->setText(next == 0 ? QStringLiteral("ADC1") : QStringLiteral("ADC2"));
    });
    adcRow->addWidget(m_adcBtn, 1);
    // Build 439 (operator, 15.11): the button as wide as when there were two;
    // in the freed half, Dither and Random of the ADC selected now (global,
    // per ADC: AnanAdc1Dither / AnanAdc1Random / AnanAdc2Dither /
    // AnanAdc2Random; Hl2Backend::ananPushAdcDitherRandom sends them).
    {
        auto* dr = new QWidget(m_adcRow);
        applyTransparentStyle(dr, QStringLiteral("adcDitherRandom"));
        auto* drl = new QHBoxLayout(dr);
        drl->setContentsMargins(4, 0, 0, 0);
        drl->setSpacing(3);
        // chkStyle: in the button-style catalogue (ButtonStyles.cpp), "overlay.check" -- build 777.
        auto addChk = [&](const QString& text, const char* what, QCheckBox*& out) {
            auto* l = new QLabel(text);
            l->setStyleSheet(kLabelStyle);
            drl->addWidget(l);
            auto* c = new QCheckBox;
            AetherSDR::ButtonStyles::apply(c, "overlay.check");
            c->setAccessibleName(QString::fromLatin1(what));
            drl->addWidget(c);
            out = c;
        };
        addChk(QStringLiteral("Dith:"), "ADC dither", m_ditherChk);
        drl->addSpacing(4);
        addChk(QStringLiteral("Rand:"), "ADC random", m_randomChk);
        drl->addStretch(1);
        m_ditherChk->setToolTip(QStringLiteral(
            "The LTC2208's dither on the ADC this receiver uses: breaks up the ADC's spurs\n"
            "at the cost of a slightly higher noise floor. Kept per ADC."));
        m_randomChk->setToolTip(QStringLiteral(
            "The LTC2208's output randomizer on the ADC this receiver uses: scrambles the\n"
            "data bits so their noise coupled back to the input forms no spurs. Kept per ADC."));
        auto bind = [this](QCheckBox* c, bool dither) {
            connect(c, &QCheckBox::toggled, this, [this, dither](bool on) {
                const int rx = AetherSDR::anan::AnanUiState::instance().rxForPan(m_panId);
                const int r = (rx == 1) ? 1 : 0;
                const int adc = std::clamp(AppSettings::instance()
                                               .value(r == 0 ? QStringLiteral("AnanRx1Adc") : QStringLiteral("AnanRx2Adc"), 0)
                                               .toInt(), 0, 1);
                const QString key = QStringLiteral("AnanAdc%1%2").arg(adc + 1).arg(dither ? QStringLiteral("Dither")
                                                                                          : QStringLiteral("Random"));
                AppSettings::instance().setValue(key, on ? QStringLiteral("True") : QStringLiteral("False"));
                AppSettings::instance().save();
            });
        };
        bind(m_ditherChk, true);
        bind(m_randomChk, false);
        adcRow->addWidget(dr, 1);
    }
    m_adcRow->setVisible(false);
    vbox->addWidget(m_adcRow);

    // THE VISIBILITY HALF OF RFC #5535, which the ruling made a condition of
    // shipping the loop above at all -- armed by default or not. Its own row
    // rather than squeezed
    // into gainRow: the line has to fit "Clipping hard  -6 dB" without
    // elliding, because a truncated warning is the failure this exists to
    // prevent. Hidden with the checkbox -- a family that cannot observe its
    // converter shows neither.
    m_frontEndIndicator = new FrontEndOverloadIndicator(this);
    m_frontEndIndicator->setObjectName(QStringLiteral("antennaFrontEndIndicator"));
    m_frontEndIndicator->setVisible(false);
    vbox->addWidget(m_frontEndIndicator);

    connect(m_autoRfGainCheck, &QPushButton::toggled, this, [this](bool on) {
        if (m_updatingFromModel)
            return;
        // ANAN-100D port: AUTO is per receiver (AnanUiState), not the HL2
        // radio-wide loop.
        if (m_rfGainIsAttenuator) {
            auto& ui = AetherSDR::anan::AnanUiState::instance();
            const int rx = ui.rxForPan(m_panId);
            // The wish is persisted per receiver; the backend decides from
            // the ADC ownership rule whether it may run.
            if (rx >= 0 && rx < 2 && ui.ownsAtt(m_panId))
                ui.setAutoWanted(rx, on);
            applyAutoRfGainToSlider(on);
            return;
        }
        applyAutoRfGainToSlider(on);
        emit autoRfGainChanged(on);
    });

    connect(m_rfGainSlider, &QSlider::valueChanged, this, [this](int v) {
        // Snap to nearest multiple of step size
        int step = m_rfGainSlider->singleStep();
        if (step < 1) step = 1;
        int snapped = qRound(static_cast<double>(v) / step) * step;
        if (snapped != v) {
            QSignalBlocker sb(m_rfGainSlider);
            m_rfGainSlider->setValue(snapped);
        }
        m_rfGainLabel->setText(rfGainReadout(snapped));
        // Only emit when the snapped value actually differs from the last
        // emitted one. Mouse drags within a single step fire valueChanged
        // with many unsnapped values that all round to the same snapped
        // value — without this guard we'd spam rfgain commands to the
        // radio on every drag tick (#1498).
        if (!m_updatingFromModel && snapped != m_lastEmittedRfGain) {
            m_lastEmittedRfGain = snapped;
            emit rfGainChanged(snapped);
            if ((!m_radioModel || m_panId.isEmpty()) && m_slice)
                m_slice->setRfGain(static_cast<float>(snapped));
        }
    });

    // Discrete front-end stages — the preamp and the attenuator, one row each,
    // in the same label + control shape as RX ANT and RF Gain above. Both rows
    // are hidden entirely on a radio that publishes no positions for them,
    // which is every family except Icom today.
    //
    // The BUTTON CARRIES ONLY THE POSITION ("P.AMP2", "20 dB", "OFF"); what
    // control it is belongs to the label. Putting both in the button gave
    // "PRE: P.AMP2" in a 56 px cell inside a fixed 180 px panel, which clipped
    // to "PRE: P.A" — a control naming a state the operator cannot read.
    // kFrontEndBtnStyle: in the button-style catalogue (ButtonStyles.cpp), "overlay.frontend" -- build 777.

    // CLICK ADVANCES ONE POSITION, and the button does not own the result: it
    // emits the request and repaints from whatever the radio reports back. A
    // checkable QPushButton would otherwise show the position the operator
    // asked for even when the radio refused it — which an IC-705 does for
    // P.AMP2 and for the attenuator above 50 MHz.
    const auto makeFrontEndRow = [&](const QString& labelText, const QString& objectName,
                                     const QString& a11yName,
                                     QPushButton** btnOut) -> QWidget* {
        auto* rowWidget = new QWidget;
        // Real container so each row can hide independently; kept transparent and
        // scoped to its own name (see applyTransparentStyle) so it paints no box.
        applyTransparentStyle(rowWidget, objectName + QStringLiteral("Row"));
        auto* row = new QHBoxLayout(rowWidget);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(4);
        auto* label = new QLabel(labelText);
        label->setStyleSheet(kLabelStyle);
        label->setFixedWidth(kLabelW);
        row->addWidget(label);
        auto* btn = new QPushButton(QStringLiteral("OFF"));
        btn->setObjectName(objectName);
        btn->setAccessibleName(a11yName);
        btn->setCheckable(true);
        btn->setFixedHeight(22);
        AetherSDR::ButtonStyles::apply(btn, "overlay.frontend");
        row->addWidget(btn, 1);
        rowWidget->setVisible(false);
        vbox->addWidget(rowWidget);
        *btnOut = btn;
        return rowWidget;
    };

    m_preampRow = makeFrontEndRow(QStringLiteral("Preamp:"),
                                  QStringLiteral("panPreampBtn"),
                                  tr("Receive preamp"), &m_preampBtn);
    m_attenuatorRow = makeFrontEndRow(QStringLiteral("Atten:"),
                                      QStringLiteral("panAttenuatorBtn"),
                                      tr("Receive attenuator"), &m_attenuatorBtn);

    // A click emits one step, then refreshFrontEndButtons() repaints from the
    // model; it is the sole owner of what the button shows. Some radios (IC-705)
    // never echo the new value, and the emit is synchronous, so nothing may
    // restore the pre-click state afterwards. A refused step is corrected by the
    // radio's next unsolicited report.
    const auto cycle = [this](const QStringList& labels, int current, auto&& emitStep) {
        if (labels.size() < 2)
            return;
        emitStep((current + 1) % labels.size());
        refreshFrontEndButtons();
    };
    connect(m_preampBtn, &QPushButton::clicked, this, [this, cycle] {
        cycle(m_preampLabels, m_preampStep,
              [this](int step) { emit preampStepChanged(step); });
    });
    connect(m_attenuatorBtn, &QPushButton::clicked, this, [this, cycle] {
        cycle(m_attenuatorLabels, m_attenuatorStep,
              [this](int step) { emit attenuatorStepChanged(step); });
    });

    // WNB row: toggle button + level slider
    auto* wnbRow = new QHBoxLayout;
    wnbRow->setSpacing(4);
    m_wnbBtn = new QPushButton("WNB");
    m_wnbBtn->setCheckable(true);
    m_wnbBtn->setFixedSize(48, 22);
    AetherSDR::ButtonStyles::apply(m_wnbBtn, "overlay.wnb");
    wnbRow->addWidget(m_wnbBtn);
    m_wnbSlider = new GuardedSlider(Qt::Horizontal);
    m_wnbSlider->setRange(0, 100);
    m_wnbSlider->setValue(50);
    applyPrimarySliderStyle(m_wnbSlider);
    wnbRow->addWidget(m_wnbSlider, 1);
    m_wnbLabel = new QLabel("50");
    m_wnbLabel->setStyleSheet(kLabelStyle);
    m_wnbLabel->setFixedWidth(kValueW);
    m_wnbLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    wnbRow->addWidget(m_wnbLabel);
    // Wrapped in a container rather than added as a bare layout, so the whole
    // row can be hidden as one unit when the radio has no wideband noise
    // blanker. Hiding the button alone would strand its level slider.
    m_wnbRow = new QWidget;
    wnbRow->setContentsMargins(0, 0, 0, 0);
    m_wnbRow->setLayout(wnbRow);
    vbox->addWidget(m_wnbRow);

    connect(m_wnbBtn, &QPushButton::toggled, this, &SpectrumOverlayMenu::wnbToggled);
    connect(m_wnbSlider, &QSlider::valueChanged, this, [this](int v) {
        m_wnbLabel->setText(QString::number(v));
        emit wnbLevelChanged(v);
    });

    // ANT panel tooltips
    m_rxAntCmb->setToolTip("Select the receive antenna port for this panadapter.");
    m_loopABtn->setToolTip("Toggle the LoopA receive loop/preselector path for this panadapter.");
    m_loopBBtn->setToolTip("Toggle the LoopB receive loop/preselector path for this panadapter.");
    m_rfGainSlider->setToolTip("Adjusts receiver IF gain. Lower values reduce strong-signal overload.");
    m_wnbBtn->setToolTip("Wideband noise blanker \u2014 suppresses correlated impulse noise across the full panadapter bandwidth.");
    m_wnbSlider->setToolTip("Adjusts WNB threshold. Higher values blank more aggressively.");

    // ANAN-100D port: wider (was 180), so the ATT and Floor sliders get real
    // length -- at 180 the ATT slider was left ~28 px between its label,
    // readout and AUTO.
    m_antPanel->setFixedWidth(200);   // 300 -> 200 (operator: a third narrower)
    updateLoopButtonVisibility();
    m_antPanel->adjustSize();
}

void SpectrumOverlayMenu::setAntennaList(const QStringList& ants)
{
    m_antList = ants;
    refreshAntennaCombo();
}

void SpectrumOverlayMenu::setPanId(const QString& id)
{
    if (m_panId == id)
        return;
    m_panId = id;
    wirePanadapterRxAntenna();
    refreshAntennaCombo();
}

void SpectrumOverlayMenu::setPanSlotIndex(int idx)
{
    if (m_panSlotIndex == idx) {
        return;
    }
    m_panSlotIndex = idx;

    // Restore this slot's saved collapsed/expanded state (client-side UI
    // preference — same per-slot persistence pattern as VfoWidget's
    // SliceFlagCollapsed_<sliceId>, keyed here by the client-assigned pan
    // slot rather than a radio-side id).
    if (m_panSlotIndex < 0) {
        return;
    }
    const bool savedExpanded =
        DisplaySettings::panMenuExpanded(m_panSlotIndex);
    if (savedExpanded != m_expanded) {
        m_expanded = savedExpanded;
        if (!m_expanded) {
            hideAllSubPanels();
        }
        updateLayout();
    }
}

void SpectrumOverlayMenu::setRadioModel(RadioModel* model)
{
    if (m_radioModel) {
        disconnect(m_radioModel, &RadioModel::antennaAliasesChanged,
                   this, &SpectrumOverlayMenu::refreshAntennaCombo);
        disconnect(m_radioModel, &RadioModel::antennaAliasesChanged,
                   this, &SpectrumOverlayMenu::syncAnanAntennas);
        disconnect(m_radioModel, &RadioModel::panNoiseFloorRangeAvailabilityChanged,
                   this, &SpectrumOverlayMenu::syncNoiseFloorRange);
    }
    if (m_panRxAntennaConnection) {
        disconnect(m_panRxAntennaConnection);
        m_panRxAntennaConnection = {};
    }
    if (m_panLoopConnection) {
        disconnect(m_panLoopConnection);
        m_panLoopConnection = {};
    }
    m_panadapter = nullptr;
    m_radioModel = model;
    if (m_radioModel) {
        connect(m_radioModel, &RadioModel::antennaAliasesChanged,
                this, &SpectrumOverlayMenu::refreshAntennaCombo);
        // ANAN-100D port: antenna names (Radio Setup -> Antennas).
        connect(m_radioModel, &RadioModel::antennaAliasesChanged,
                this, &SpectrumOverlayMenu::syncAnanAntennas);
        connect(m_radioModel, &RadioModel::panNoiseFloorRangeAvailabilityChanged,
                this, &SpectrumOverlayMenu::syncNoiseFloorRange);
    }
    wirePanadapterRxAntenna();
    refreshAntennaCombo();
}

void SpectrumOverlayMenu::wirePanadapterRxAntenna()
{
    if (m_panRxAntennaConnection) {
        disconnect(m_panRxAntennaConnection);
        m_panRxAntennaConnection = {};
    }
    if (m_panLoopConnection) {
        disconnect(m_panLoopConnection);
        m_panLoopConnection = {};
    }
    if (m_panNoiseFloorRangeConnection) {
        disconnect(m_panNoiseFloorRangeConnection);
        m_panNoiseFloorRangeConnection = {};
    }
    m_panadapter = nullptr;
    syncNoiseFloorRange();

    if (!m_radioModel || m_panId.isEmpty())
        return;

    m_panadapter = m_radioModel->panadapter(m_panId);
    if (!m_panadapter)
        return;

    m_panNoiseFloorRangeConnection =
        connect(m_panadapter, &PanadapterModel::noiseFloorRangeChanged,
                this, &SpectrumOverlayMenu::syncNoiseFloorRange);
    syncNoiseFloorRange();

    m_panRxAntennaConnection =
        connect(m_panadapter, &PanadapterModel::rxAntennaChanged,
                this, [this](const QString& ant) {
        m_updatingFromModel = true;
        setRxAntennaComboToken(ant);
        m_updatingFromModel = false;
        updateLoopButtonVisibility();
    });
    // Build 248: ANAN -- a choice on the VFO flag comes back as the slice's
    // antenna; the ANT panel's buttons follow it.
    connect(m_slice, &SliceModel::rxAntennaChanged, this, [this] { syncAnanAntennas(); });
    connect(m_slice, &SliceModel::txAntennaChanged, this, [this] { syncAnanAntennas(); });
    m_panLoopConnection =
        connect(m_panadapter, &PanadapterModel::loopChanged,
                this, &SpectrumOverlayMenu::setLoopState);
    setLoopState(m_panadapter->loopA(), m_panadapter->loopB());
}

void SpectrumOverlayMenu::syncNoiseFloorRange()
{
    if (!m_floorRangeSlider) {
        return;
    }
    const std::optional<double> db = m_panadapter ? m_panadapter->noiseFloorRange()
                                                   : std::nullopt;
    QString reason = m_radioModel ? m_radioModel->panNoiseFloorRangeUnavailableReason()
                                  : tr("Connect to a radio to use Noise Floor Range.");
    if (reason.isEmpty() && !db) {
        reason = tr("Waiting for the radio to report this panadapter's noise floor range.");
    }
    if (db) {
        const QSignalBlocker blocker(m_floorRangeSlider);
        m_floorRangeSlider->setValue(qRound(*db / kNoiseFloorRangeStepDb));
        m_floorRangeLabel->setText(QString::number(*db, 'f', 1));
    } else {
        m_floorRangeLabel->setText(QStringLiteral("-"));
    }
    m_floorRangeSlider->setEnabled(reason.isEmpty());
    const QString description = reason.isEmpty()
        ? tr("How far the measured noise floor may move, in dB, before the radio "
             "repositions this panadapter. A larger range steadies the display at "
             "high zoom. Applies while FFT Floor is on Auto.")
        : reason;
    m_floorRangeSlider->setToolTip(description);
    m_floorRangeSlider->setAccessibleDescription(description);
}

void SpectrumOverlayMenu::requestNoiseFloorRange()
{
    if (!m_radioModel || !m_panadapter || !m_floorRangeSlider) {
        return;
    }
    const double db = m_floorRangeSlider->value() * kNoiseFloorRangeStepDb;
    if (m_panadapter->noiseFloorRange() == db) {
        return;
    }
    if (m_radioModel->requestPanControl(m_panadapter, {PanControlField::NoiseFloorRange, db})
        != ReceiveDispatch::Dispatched) {
        syncNoiseFloorRange();   // refused: show the radio's value again
    }
}

QString SpectrumOverlayMenu::currentRxAntennaToken() const
{
    SliceModel* targetSlice =
        antennaTargetSliceForPan(m_radioModel, m_slice, m_panId);
    if (m_panadapter && !m_panadapter->rxAntenna().isEmpty())
        return m_panadapter->rxAntenna();
    if (targetSlice)
        return targetSlice->rxAntenna();
    return m_rxAntCmb ? m_rxAntCmb->currentData().toString() : QString();
}

void SpectrumOverlayMenu::refreshAntennaCombo()
{
    if (!m_rxAntCmb)
        return;
    const QString cur = currentRxAntennaToken();
    QStringList options;
    auto append = [&options](const QString& token) {
        if (!token.isEmpty() && !options.contains(token)) {
            options.append(token);
        }
    };

    SliceModel* targetSlice =
        antennaTargetSliceForPan(m_radioModel, m_slice, m_panId);
    if (targetSlice) {
        for (const QString& token : targetSlice->rxAntennaList()) {
            append(token);
        }
    }
    const bool publishedReceiveOnly = targetSlice && !targetSlice->rxAntennaList().isEmpty()
        && m_radioModel && m_radioModel->isConnected()
        && !m_radioModel->backendCapabilities().canTransmit;
    if (!publishedReceiveOnly) {
        for (const QString& token : m_antList) {
            append(token);
        }
        if (m_radioModel) {
            for (const QString& token : m_radioModel->knownAntennaTokens()) {
                append(token);
            }
        }
        append(cur);
        if (options.isEmpty()) {
            append(QStringLiteral("ANT1"));
            append(QStringLiteral("ANT2"));
        }
    }
    QSignalBlocker sb(m_rxAntCmb);
    m_rxAntCmb->clear();
    for (const QString& ant : options) {
        m_rxAntCmb->addItem(antennaComboLabel(ant, options), ant);
    }
    setRxAntennaComboToken(cur);
    updateLoopButtonVisibility();
}

void SpectrumOverlayMenu::setRxAntennaComboToken(const QString& token)
{
    if (!m_rxAntCmb)
        return;
    for (int i = 0; i < m_rxAntCmb->count(); ++i) {
        if (m_rxAntCmb->itemData(i).toString() == token) {
            m_rxAntCmb->setCurrentIndex(i);
            updateLoopButtonVisibility();
            return;
        }
    }
    updateLoopButtonVisibility();
}

QString SpectrumOverlayMenu::antennaComboLabel(const QString& token,
                                               const QStringList& options) const
{
    if (!m_radioModel) {
        return token;
    }
    return m_radioModel->antennaDisplayName(
        token, m_radioModel->antennaAliasNeedsDisambiguation(token, options));
}

void SpectrumOverlayMenu::setSlice(SliceModel* slice)
{
    if (m_slice)
        m_slice->disconnect(this);
    m_slice = slice;
    m_lastHighlightedBand.clear();
    refreshAntennaCombo();
    updateActiveBandHighlight();
    if (!m_slice) return;

    connect(m_slice, &SliceModel::frequencyChanged, this, [this](double /*freqMhz*/) {
        updateActiveBandHighlight();
    });

    connect(m_slice, &SliceModel::rxAntennaChanged, this, [this](const QString& ant) {
        if (m_panadapter && !m_panadapter->rxAntenna().isEmpty())
            return;
        m_updatingFromModel = true;
        setRxAntennaComboToken(ant);
        m_updatingFromModel = false;
        updateLoopButtonVisibility();
    });

    connect(m_slice, &SliceModel::rfGainChanged, this, [this](float gain) {
        if (m_panadapter)
            return;
        m_updatingFromModel = true;
        QSignalBlocker sb(m_rfGainSlider);
        m_rfGainSlider->setValue(static_cast<int>(gain));
        m_rfGainLabel->setText(
            rfGainReadout(static_cast<int>(gain)));
        m_updatingFromModel = false;
    });

    // DSP toggle/level wiring lived here when the overlay carried a DSP
    // sub-panel.  Slice DSP now lives on VfoWidget (radio-side) and the
    // AetherDSP applet (client-side) — those widgets own their own slice
    // bindings.

    syncAntPanel();
    syncDaxPanel();
}

void SpectrumOverlayMenu::setBandPlanManager(BandPlanManager* manager)
{
    if (m_bandPlanManager == manager) {
        return;
    }
    if (m_bandPlanManager) {
        disconnect(m_bandPlanManager, nullptr, this, nullptr);
    }
    m_bandPlanManager = manager;
    if (m_bandPlanManager) {
        connect(m_bandPlanManager, &BandPlanManager::planChanged,
                this, [this]() {
            m_lastHighlightedBand.clear();
            updateActiveBandHighlight();
        });
    }
    m_lastHighlightedBand.clear();
    updateActiveBandHighlight();
}

void SpectrumOverlayMenu::syncAntPanel()
{
    if (!m_slice && !m_panadapter) return;
    m_updatingFromModel = true;
    setRxAntennaComboToken(currentRxAntennaToken());
    const int gain = m_panadapter ? m_panadapter->rfGain()
                                  : static_cast<int>(m_slice->rfGain());
    {
        QSignalBlocker sb(m_rfGainSlider);
        m_rfGainSlider->setValue(gain);
    }
    // THE UNIT, not a hardcoded " dB". This is the site that undid the other
    // three: setRfGainRange had already published "%" and setRfGain had
    // rendered it, and then syncAntPanel — which runs on every antenna and
    // slice sync — repainted the same number with a decibel suffix the radio
    // never claimed.
    m_rfGainLabel->setText(rfGainReadout(gain));
    m_updatingFromModel = false;
    updateLoopButtonVisibility();
    syncAnanAntennas();   // build 248: the ANAN buttons, current when the panel opens
}

// ── DAX sub-panel ─────────────────────────────────────────────────────────────

void SpectrumOverlayMenu::buildDaxPanel()
{
    m_daxPanel = new QWidget(parentWidget());
    m_daxPanel->setCursor(Qt::ArrowCursor);   // ANAN-100D port: arrow, not the pan's cursor
    applyPanelStyle(m_daxPanel, QStringLiteral("daxPanel"));
    m_daxPanel->hide();

    auto* vb = new QVBoxLayout(m_daxPanel);
    vb->setContentsMargins(6, 6, 6, 6);
    vb->setSpacing(4);

    auto* iqRow = new QHBoxLayout;
    iqRow->setSpacing(4);
    auto* iqLbl = new QLabel("IQ Ch");
    iqLbl->setStyleSheet(kLabelStyle);
    iqRow->addWidget(iqLbl);
    m_daxIqCmb = new GuardedComboBox;
    m_daxIqCmb->addItems({"None", "1", "2", "3", "4"});
    AetherSDR::applyComboStyle(m_daxIqCmb);
    iqRow->addWidget(m_daxIqCmb, 1);
    vb->addLayout(iqRow);

    connect(m_daxIqCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
        if (!m_updatingFromModel)
            emit daxIqChannelChanged(idx);
    });

    // WFM software demodulator toggle. WFM demodulates this pan's DAX IQ stream
    // on the PC (mode-independent, raw IQ) for the menu's slice — so it lives
    // here, right below the IQ-channel selector it depends on. (#3853)
    m_wfmBtn = new QPushButton("WFM");
    m_wfmBtn->setCheckable(true);
    m_wfmBtn->setToolTip(
        tr("Software FM demodulator (DAX IQ → Hi-Fi Cable). Demodulates this "
           "pan's DAX IQ stream for the active slice; mode-independent."));
    AetherSDR::ButtonStyles::apply(m_wfmBtn, "overlay.wfm");
    connect(m_wfmBtn, &QPushButton::toggled, this, [this](bool on) {
        if (m_updatingFromModel) return;
        if (!m_slice) {
            // No slice to demod — un-stick the toggle without emitting.
            QSignalBlocker sb(m_wfmBtn);
            m_wfmBtn->setChecked(false);
            return;
        }
        emit wfmToggleRequested(on, m_slice->sliceId());
    });
    vb->addWidget(m_wfmBtn);

    m_daxPanel->setFixedWidth(140);
    m_daxPanel->adjustSize();
}

void SpectrumOverlayMenu::setWfmActive(bool on, int sliceId)
{
    if (!m_wfmBtn || !m_slice || m_slice->sliceId() != sliceId) return;
    QSignalBlocker sb(m_wfmBtn);
    m_wfmBtn->setChecked(on);
}

void SpectrumOverlayMenu::syncDaxPanel()
{
    // DAX IQ combo is synced via syncDaxIqChannel() from PanadapterModel.
    // Regular DAX channel is managed by the VFO widget.
}

void SpectrumOverlayMenu::syncDaxIqChannel(int channel)
{
    if (!m_daxIqCmb) return;
    QSignalBlocker sb(m_daxIqCmb);
    int idx = qBound(0, channel, m_daxIqCmb->count() - 1);
    m_daxIqCmb->setCurrentIndex(idx);
}

void SpectrumOverlayMenu::toggleDaxPanel()
{
    bool wasVisible = m_daxPanelVisible;
    hideAllSubPanels();
    if (!wasVisible) {
        syncDaxPanel();
        m_daxPanelVisible = true;
        int btnCenterY = m_menuBtns[kBtnDax]->y() + m_menuBtns[kBtnDax]->height() / 2;
        int panelY = y() + btnCenterY - m_daxPanel->sizeHint().height() / 2;
        m_daxPanel->move(x() + width(), std::max(m_topLimit, panelY));
        m_daxPanel->raise();
        m_daxPanel->show();
        AetherSDR::ButtonStyles::apply(m_menuBtns[kBtnDax], "overlay.menu.active");
    }
}

void SpectrumOverlayMenu::buildMemoryPanel()
{
    m_memoryPanel = new MemoryBrowsePanel(parentWidget());
    m_memoryPanel->setCursor(Qt::ArrowCursor);   // ANAN-100D port: arrow, not the pan's cursor
    m_memoryPanel->hide();
    // ANAN fork build 1012 (operator, 07.12: "the memory window behaves the
    // same [closes on a click] -- fix it too"): a memory recalled from the
    // list leaves the list open, as a band from the Band panel (build 1011).
    connect(m_memoryPanel, &MemoryBrowsePanel::memoryActivated, this,
            [this](int memoryIndex) {
        emit memoryActivated(memoryIndex, m_panId);
    });
    connect(m_memoryPanel, &MemoryBrowsePanel::quickAddRequested, this, [this]() {
        hideAllSubPanels();
        emit quickAddMemoryRequested(m_panId);
    });
    // Build 528: the list stays open -- several can be removed in a row.
    connect(m_memoryPanel, &MemoryBrowsePanel::removeRequested, this,
            &SpectrumOverlayMenu::removeMemoryRequested);
}

void SpectrumOverlayMenu::toggleMemoryPanel()
{
    const bool wasVisible = m_memoryPanelVisible;
    hideAllSubPanels();
    if (!wasVisible && m_memoryPanel) {
        m_memoryPanelVisible = true;
        const int panelH = m_memoryPanel->sizeHint().height();
        int panelY = y();
        if (auto* parent = parentWidget())
            panelY = std::clamp(panelY, m_topLimit,
                                qMax(m_topLimit, parent->height() - panelH));
        else
            panelY = std::max(m_topLimit, panelY);
        m_memoryPanel->move(x() + width(), panelY);
        m_memoryPanel->raise();
        m_memoryPanel->show();
        AetherSDR::ButtonStyles::apply(m_menuBtns[kBtnMemoryBrowse], "overlay.menu.active");
        m_memoryPanel->focusClosestToFrequency(m_slice ? m_slice->frequency() : -1.0);
    }
}

// ── Sub-panel toggle helpers ──────────────────────────────────────────────────

void SpectrumOverlayMenu::hideAllSubPanels()
{
    m_bandPanelVisible = false;
    if (m_bandPanel) m_bandPanel->hide();
    m_xvtrPanelVisible = false;
    if (m_xvtrPanel) m_xvtrPanel->hide();
    m_antPanelVisible = false;
    if (m_antPanel) m_antPanel->hide();
    m_daxPanelVisible = false;
    if (m_daxPanel) m_daxPanel->hide();
    m_displayPanelVisible = false;
    if (m_displayPanel) m_displayPanel->hide();
    m_memoryPanelVisible = false;
    if (m_memoryPanel) m_memoryPanel->hide();
    for (int idx : {kBtnBand, kBtnAnt, kBtnDisplay,
                    kBtnMemoryBrowse, kBtnDax}) {
        if (idx >= 0 && idx < m_menuBtns.size())
            AetherSDR::ButtonStyles::apply(m_menuBtns[idx], "overlay.menu");
    }
}

void SpectrumOverlayMenu::showBandPanelAt(const QPoint& pos)
{
    if (!m_bandPanel)
        return;

    updateActiveBandHighlight();
    m_bandPanelVisible = true;
    m_bandPanel->move(pos);
    m_bandPanel->raise();
    m_bandPanel->show();
    AetherSDR::ButtonStyles::apply(m_menuBtns[kBtnBand], "overlay.menu.active");
}

// ANAN fork build 1011 (operator, 06.12: "the band window still closes on a
// press" -- on a band button: it must stay open). The band is selected as
// before, but the panel stays; the clicked (checkable) button's own toggle is
// undone by re-evaluating the highlight (the cached band cleared, so the same
// band clicked again stays lit), and the slice's frequency change moves the
// highlight to the new band.
void SpectrumOverlayMenu::bandButtonClicked(const QString& bandName, double freqMhz,
                                            const QString& mode)
{
    emit bandSelected(bandName, freqMhz, mode);
    m_lastHighlightedBand.clear();
    updateActiveBandHighlight();
}

void SpectrumOverlayMenu::toggleBandPanel()
{
    const bool wasVisible = m_bandPanel && m_bandPanel->isVisible();
    hideAllSubPanels();
    if (!wasVisible)
        showBandPanelAt(QPoint(x() + width(), y()));
}

void SpectrumOverlayMenu::toggleAntPanel()
{
    bool wasVisible = m_antPanelVisible;
    hideAllSubPanels();
    if (!wasVisible) {
        syncAntPanel();
        m_antPanelVisible = true;
        int antBtnCenterY = m_menuBtns[kBtnAnt]->y() + m_menuBtns[kBtnAnt]->height() / 2;
        int panelY = y() + antBtnCenterY - m_antPanel->sizeHint().height() / 2;
        m_antPanel->move(x() + width(), std::max(m_topLimit, panelY));
        m_antPanel->raise();
        m_antPanel->show();
        AetherSDR::ButtonStyles::apply(m_menuBtns[kBtnAnt], "overlay.menu.active");
    }
}

// ── Main menu toggle and layout ───────────────────────────────────────────────

void SpectrumOverlayMenu::toggle()
{
    m_expanded = !m_expanded;
    if (!m_expanded) {
        // ANAN fork build 1006 (operator, 06.12: "the arrow that hides the
        // buttons keeps the open menu windows and opens them again when the
        // buttons are shown"). One sub-panel is open at a time; its button
        // is remembered for the next expand.
        // Build 1012 (operator, 07.12: "only the opening of these two
        // windows is remembered, the others are not needed"): Band and
        // Memory only.
        if (m_bandPanelVisible || (m_bandPanel && m_bandPanel->isVisible()))
            m_panelBeforeCollapse = kBtnBand;
        else if (m_memoryPanelVisible)
            m_panelBeforeCollapse = kBtnMemoryBrowse;
        else
            m_panelBeforeCollapse = -1;
        hideAllSubPanels();
    }
    updateLayout();
    if (m_expanded && m_panelBeforeCollapse >= 0) {
        // Build 1006: after the layout, so the panel sits by its button.
        // ANAN fork build 1010 (operator, 06.12: "restored by the arrow, the
        // band panel opens inactive, without the current band lit, and closes
        // on a click on any button -- make the expand really press the
        // remembered button and open the full window"): opened inside the
        // arrow's own click it was not the panel the button opens. Now the
        // remembered button itself is clicked, once the arrow's click is over
        // (queued), so everything a press on it does happens.
        const int reopen = m_panelBeforeCollapse;
        m_panelBeforeCollapse = -1;
        QTimer::singleShot(0, this, [this, reopen]() {
            if (!m_expanded || reopen < 0 || reopen >= m_menuBtns.size())
                return;
            QPushButton* btn = m_menuBtns[reopen];
            if (btn && btn->isVisible() && btn->isEnabled())
                btn->click();
        });
    }

    // Persist per-slot so each panadapter remembers its own collapsed state
    // across restarts (see setPanSlotIndex()).
    if (m_panSlotIndex >= 0) {
        DisplaySettings::setPanMenuExpanded(m_panSlotIndex, m_expanded);
    }
}

void SpectrumOverlayMenu::updateLayout()
{
    constexpr int pad = 2;
    // ANAN fork build 294 (operator, 11.11: "the gap between the buttons lets
    // the panadapter show through; reduce it"): 0 (was 2) -- the buttons
    // stack edge to edge, their borders meeting.
    constexpr int gap = 0;

    m_toggleBtn->setText(m_expanded ? QStringLiteral("\u2190") : QStringLiteral("\u2192"));
    m_toggleBtn->move(pad, pad);
    // ANAN fork build 636 (operator, 22.11: "when the other buttons are
    // hidden, make the arrow button as small as possible, just the arrow"):
    // collapsed it is a square of the arrow's size.
    constexpr int kCollapsedBtn = 18;
    if (!m_expanded) {
        m_toggleBtn->setFixedSize(kCollapsedBtn, kCollapsedBtn);
        setFixedSize(pad + kCollapsedBtn + pad, pad + kCollapsedBtn + pad);
        for (auto* btn : m_menuBtns)
            btn->setVisible(false);
        return;
    }
    m_toggleBtn->setFixedSize(BTN_W, BTN_H);

    int y = pad + BTN_H + gap;
    int shownBtns = 0;
    for (int idx = 0; idx < m_menuBtns.size(); ++idx) {
        auto* btn = m_menuBtns[idx];
        // A button the radio cannot back stays hidden even when expanded, and
        // the ones below it close the gap — a blank slot would read as a
        // rendering fault rather than an absent feature.
        //
        // EVERY capability-hidden button has to be named here. This loop runs
        // on every expand/collapse and sets each button's visibility outright,
        // so a hide applied anywhere else is undone by the next toggle — which
        // is how the DAX button (hidden by setDaxStreamsAvailable() on a radio
        // with no DAX plane) came back on a Hermes-Lite 2 the first time the
        // operator collapsed and reopened the menu, offering WFM on a stream
        // nothing feeds.
        // Build 1239: +TNF by the Appearance check box "Show TNF Button".
        const bool available =
            (idx == kBtnDax)      ? m_daxStreamsAvailable
            : (idx == kBtnAddTnf) ? m_tnfButtonShown
                                  : true;
        btn->setVisible(m_expanded && available);
        if (m_expanded && available) {
            btn->move(pad, y);
            y += BTN_H + gap;
            ++shownBtns;
        }
    }

    int totalH = m_expanded ? (pad + BTN_H + gap + shownBtns * (BTN_H + gap))
                            : (pad + BTN_H + pad);
    setFixedSize(pad + BTN_W + pad, totalH);
}

// ── Display sub-panel ─────────────────────────────────────────────────────────

void SpectrumOverlayMenu::buildDisplayPanel()
{
    m_displayPanel = new QWidget(parentWidget());
    m_displayPanel->setCursor(Qt::ArrowCursor);   // ANAN-100D port: arrow, not the pan's cursor
    applyPanelStyle(m_displayPanel, QStringLiteral("displayPanel"));
    m_displayPanel->hide();

    // #3969: the panel's ~24 rows exceed a short window's height, so the grid
    // lives on a content widget inside a scroll area (same pattern as
    // RadioSetupDialog::wrapTabInScrollArea) and toggleDisplayPanel() clamps
    // the shown height. The scroll area, its viewport and the content widget
    // each declare themselves transparent so the panel's own background shows
    // through the scroll machinery — a QScrollArea viewport otherwise fills
    // itself with the palette's base colour and hides it.
    auto* panelLayout = new QVBoxLayout(m_displayPanel);
    panelLayout->setContentsMargins(1, 1, 1, 1);  // keep the 1px panel border visible
    m_displayScroll = new QScrollArea;
    applyTransparentStyle(m_displayScroll, QStringLiteral("displayPanelScroll"));
    m_displayScroll->verticalScrollBar()->setObjectName(
        QStringLiteral("displayPanelScrollBar"));
    m_displayScroll->setWidgetResizable(true);
    m_displayScroll->setFrameShape(QFrame::NoFrame);
    m_displayScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_displayScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    applyTransparentStyle(m_displayScroll->viewport(),
                          QStringLiteral("displayPanelViewport"));
    auto* displayContent = new QWidget;
    applyTransparentStyle(displayContent, QStringLiteral("displayPanelContent"));
    m_displayScroll->setWidget(displayContent);
    panelLayout->addWidget(m_displayScroll);

    auto* grid = new QGridLayout(displayContent);
    grid->setContentsMargins(8, 6, 8, 6);
    grid->setSpacing(4);
    grid->setColumnStretch(1, 1);

    // Build 794 (operator, 26.11): the field names as bright as the values
    // (were #8090a0, dimmed), the same plain colour in every theme.
    auto labelStyle = QStringLiteral("QLabel { color: #c8d8e8; font-size: 10px; border: none; }");
    auto valStyle   = QStringLiteral("QLabel { color: #c8d8e8; font-size: 10px; border: none;"
                                      " min-width: 24px; }");
    // Build 777: the Display panel buttons take "overlay.display" from the
    // button-style catalogue (ButtonStyles.cpp); this copy is kept only for
    // the scope-mode row below, whose one sheet is scoped and set plainly.
    auto btnStyle = QStringLiteral(
        "QPushButton { background: #1a2a3a; color: #c8d8e8; border: 1px solid #205070;"
        " border-radius: 3px; font-size: 10px; font-weight: bold; padding: 2px 6px; }"
        "QPushButton:hover { background: #204060; }"
        "QPushButton:checked { background: #006040; color: #00ff88; border-color: #00a060; }");

    int row = 0;
    // Grid columns: 0=label, 1=button (optional), 2=slider, 3=value
    const QString widestValueText = QStringLiteral("-260 dBm");
    int valueColumnWidth = 28;
    auto reserveValueColumnLabel = [&](QLabel* label) {
        valueColumnWidth = std::max(valueColumnWidth,
                                    reserveValueLabelText(label, widestValueText,
                                                          valueColumnWidth));
        grid->setColumnMinimumWidth(3, valueColumnWidth);
    };

    // Helper: label col 0, slider col 1-2, value col 3
    auto makeRow = [&](const QString& text, int lo, int hi, int def,
                       QSlider*& slider, QLabel*& valLbl,
                       QLabel** titleLbl = nullptr) {
        auto* lbl = new QLabel(text);
        lbl->setStyleSheet(labelStyle);
        if (titleLbl) {
            *titleLbl = lbl;
        }
        grid->addWidget(lbl, row, 0);

        slider = new GuardedSlider(Qt::Horizontal);
        slider->setRange(lo, hi);
        slider->setValue(def);
        applyPrimarySliderStyle(slider);
        grid->addWidget(slider, row, 1, 1, 2);

        valLbl = new QLabel(QString::number(def));
        valLbl->setStyleSheet(valStyle);
        reserveValueColumnLabel(valLbl);
        valLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(valLbl, row, 3);
        ++row;
    };

    // Helper: label col 0, button col 1, slider col 2, value col 3
    auto makeRowWithBtn = [&](const QString& text, int lo, int hi, int def,
                              QSlider*& slider, QLabel*& valLbl,
                              QPushButton*& btn, const QString& btnText,
                              QLabel** titleLbl = nullptr) {
        auto* lbl = new QLabel(text);
        lbl->setStyleSheet(labelStyle);
        if (titleLbl) {
            *titleLbl = lbl;
        }
        grid->addWidget(lbl, row, 0);

        btn = new QPushButton(btnText);
        btn->setCheckable(true);
        btn->setFixedSize(36, 18);
        AetherSDR::ButtonStyles::apply(btn, "overlay.display");
        grid->addWidget(btn, row, 1);

        slider = new GuardedSlider(Qt::Horizontal);
        slider->setRange(lo, hi);
        slider->setValue(def);
        applyPrimarySliderStyle(slider);
        grid->addWidget(slider, row, 2);

        valLbl = new QLabel(QString::number(def));
        valLbl->setStyleSheet(valStyle);
        reserveValueColumnLabel(valLbl);
        valLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(valLbl, row, 3);
        ++row;
    };


    // Helper: section header — small-caps label + thin divider, spans all 4
    // columns. Splits the panel into Panadapter / Waterfall / Background /
    // Appearance / 3D View / System groups so users can scan for the control
    // they want instead of reading a flat 24-row list top to bottom.
    bool firstHeader = true;
    auto makeHeader = [&](const QString& text) {
        if (!firstHeader) {
            grid->setRowMinimumHeight(row, 8);  // breathing room above each new group
            ++row;
        }
        firstHeader = false;

        auto* hdr = new QLabel(text);
        AetherSDR::ThemeManager::instance().applyStyleSheet(hdr,
            "QLabel { color: {{color.accent}}; font-size: 9px; font-weight: bold; border: none; }");
        grid->addWidget(hdr, row, 0, 1, 4);
        ++row;

        auto* line = new QFrame;
        line->setFrameShape(QFrame::HLine);
        AetherSDR::ThemeManager::instance().applyStyleSheet(line,
            "QFrame { background: {{color.border.strong}}; max-height: 1px; border: none; }");
        grid->addWidget(line, row, 0, 1, 4);
        ++row;
    };

    // ── Toggle button row ─────────────────────────────────────────────────
    makeHeader("PANADAPTER");
    {
        auto* toggleRow = new QWidget;
        applyTransparentStyle(toggleRow, QStringLiteral("displayPanelToggleRow"));
        auto* toggleLayout = new QHBoxLayout(toggleRow);
        toggleLayout->setContentsMargins(0, 2, 0, 2);
        toggleLayout->setSpacing(3);

        // Use the shared btnStyle so Heat Map / Grid / Wt Avg get the same
        // 1 px frame (blue unchecked, green checked) as the FFT Floor "Auto"
        // button and the other row-end action buttons. The toggleRow container
        // declares itself borderless above for the same reason the Ant panel's
        // front-end rows do — a real widget inside a panel is a surface a
        // cascading panel frame can land on. #4440 scoped this panel, so
        // nothing cascades here today and the rule is defensive.
        auto makeToggle = [&](const QString& text, QPushButton*& btn, bool checked = false) {
            btn = new QPushButton(text);
            btn->setCheckable(true);
            btn->setChecked(checked);
            AetherSDR::ButtonStyles::apply(btn, "overlay.display");
            btn->setFixedHeight(20);
            toggleLayout->addWidget(btn);
        };

        makeToggle("Heat Map", m_heatMapBtn);
        makeToggle("Grid", m_showGridBtn, true);
        makeToggle("Log Avg", m_weightedAvgBtn);
        m_heatMapBtn->setObjectName("displayHeatMapBtn");
        m_showGridBtn->setObjectName("displayShowGridBtn");
        m_weightedAvgBtn->setObjectName("displayWeightedAvgBtn");

        grid->addWidget(toggleRow, row, 0, 1, 4);
        ++row;

        connect(m_heatMapBtn, &QPushButton::toggled, this, [this](bool on) {
            emit fftHeatMapChanged(on);
        });
        connect(m_showGridBtn, &QPushButton::toggled, this, [this](bool on) {
            emit showGridChanged(on);
        });
        connect(m_weightedAvgBtn, &QPushButton::toggled, this, [this](bool on) {
            emit fftWeightedAverageChanged(on);
        });
    }

    // Scope mode, for a radio whose panadapter is its own scope (Icom). First in
    // the group because it changes what every spectrum gesture does. An
    // Icom-only cluster: built for that family alone (setRadioFamily), and
    // dimmed with a reason on an Icom whose model or firmware has no choice.
    {
        m_scopeModeRow = new QWidget;
        // The label and the buttons rebuilt per radio share the row's one
        // stylesheet, scoped to it, with the panel's label and button looks.
        const QString scoped = QStringLiteral("QWidget#displayScopeModeRow ");
        applyTransparentStyle(m_scopeModeRow, QStringLiteral("displayScopeModeRow"),
                              QString(labelStyle).replace(QStringLiteral("QLabel"),
                                                          scoped + QStringLiteral("QLabel"))
                                  + QString(btnStyle).replace(
                                      QStringLiteral("QPushButton"),
                                      scoped + QStringLiteral("QPushButton")));
        m_scopeModeLayout = new QHBoxLayout(m_scopeModeRow);
        m_scopeModeLayout->setContentsMargins(0, 2, 0, 2);
        m_scopeModeLayout->setSpacing(3);
        m_scopeModeLayout->addWidget(new QLabel(tr("Scope:")));
        m_scopeModeRow->setToolTip(tr(
            "How the radio's scope window follows the VFO.\n"
            "Center: the window is centered on the VFO; dragging retunes.\n"
            "Scroll-F: the window stays put; click to tune, drag to scroll.\n"
            "  A drag stops before the VFO leaves the screen.\n"
            "Fixed: as Scroll-F, but the window can be dragged away from\n"
            "  the VFO; AetherSDR follows the VFO when you tune off-screen.\n"
            "Scroll-F and Fixed rewrite the radio's stored Fixed Edges\n"
            "preset 4; presets 1-3 are left as you set them."));
        rebuildScopeModeButtons();
        grid->addWidget(m_scopeModeRow, row, 0, 1, 4);
        ++row;
    }

    // ── Sliders ───────────────────────────────────────────────────────────

    // AVG
    makeRow("FFT AVG:", 0, 100, 0, m_avgSlider, m_avgLabel);
    m_avgSlider->setObjectName("displayFftAvgSlider");
    connect(m_avgSlider, &QSlider::valueChanged, this, [this](int v) {
        m_avgLabel->setText(QString::number(v));
        emit fftAverageChanged(v);
    });

    // ANAN port (build 199): no FFT FPS or De-comb rows. The FPS is fixed at
    // 25 (MainWindow_Wiring requests it for a locally shaped pan); de-comb
    // stays off (SpectrumWidget::loadFftTraceShaping). The members stay null;
    // every sync below checks them.
    //
    // Build 229 (operator, 09.11: with the finer bins of build 225 the trace
    // may want coarsening again): FFT Smooth is back, 0 (off) by default,
    // saved per panadapter like the rest of this panel.
    makeRow("FFT Smooth:", 0, AetherSDR::kFftSmoothingMaxHalfWidthPx, 0,
            m_smoothSlider, m_smoothLabel);
    m_smoothSlider->setObjectName("displayFftSmoothSlider");
    m_smoothSlider->setAccessibleName(tr("FFT smoothing"));
    m_smoothSlider->setToolTip(
        tr("Coarsens the spectrum trace across frequency: each point is the "
           "average power of its neighbours up to this many pixels either side.\n"
           "The waterfall and the noise-floor readings are not affected. 0 = off."));
    m_smoothLabel->setText(offOrValueText(0));
    connect(m_smoothSlider, &QSlider::valueChanged, this, [this](int v) {
        m_smoothLabel->setText(offOrValueText(v));
        emit fftSmoothingChanged(v);
    });

    // Line Width
    {
        auto* lbl = new QLabel("FFT Line:");
        lbl->setStyleSheet(labelStyle);
        grid->addWidget(lbl, row, 0);

        // Trace line color — independent of the fill color (#4239). Mirrors the
        // "FFT Fill" row's color-button-in-column-1 layout for symmetry.
        m_lineColorBtn = new QPushButton;
        m_lineColorBtn->setObjectName("displayFftLineColorBtn");
        m_lineColorBtn->setFixedSize(18, 18);
        m_lineColorBtn->setStyleSheet(colorPickerBtnStyle(m_lineColor.name()));
        m_lineColorBtn->setToolTip("Choose trace line color");
        grid->addWidget(m_lineColorBtn, row, 1);

        auto* lineWidthSlider = new GuardedSlider(Qt::Horizontal);
        lineWidthSlider->setRange(0, 10);
        lineWidthSlider->setValue(2);
        lineWidthSlider->setSingleStep(1);
        lineWidthSlider->setPageStep(1);
        lineWidthSlider->setObjectName("displayFftLineWidthSlider");
        // Drag popup mirrors the adjacent value label's units (line width in
        // px, not the raw 0-10 slider steps).
        lineWidthSlider->setDragValueFormatter([](int v) {
            return v == 0 ? QStringLiteral("Off") : QString::number(v * 0.5f, 'f', 1);
        });
        m_lineWidthSlider = lineWidthSlider;
        applyPrimarySliderStyle(m_lineWidthSlider);
        grid->addWidget(m_lineWidthSlider, row, 2);

        m_lineWidthLabel = new QLabel("1.0");
        m_lineWidthLabel->setStyleSheet(valStyle);
        reserveValueColumnLabel(m_lineWidthLabel);
        m_lineWidthLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(m_lineWidthLabel, row, 3);
        ++row;

        connect(m_lineWidthSlider, &QSlider::valueChanged, this, [this](int v) {
            float w = v * 0.5f;
            m_lineWidthLabel->setText(v == 0 ? "Off" : QString::number(w, 'f', 1));
            emit fftLineWidthChanged(w);
        });
        connect(m_lineColorBtn, &QPushButton::clicked, this, [this] {
            QColor c = QColorDialog::getColor(m_lineColor, this, "FFT Line Color",
                                               QColorDialog::DontUseNativeDialog);
            if (c.isValid()) {
                m_lineColor = c;
                m_lineColorBtn->setStyleSheet(colorPickerBtnStyle(c.name()));
                emit fftLineColorChanged(c);
            }
        });
    }

    // Fill: color picker button + slider
    {
        auto* lbl = new QLabel("FFT Fill:");
        lbl->setStyleSheet(labelStyle);
        grid->addWidget(lbl, row, 0);

        m_fillColorBtn = new QPushButton;
        m_fillColorBtn->setObjectName("displayFftFillColorBtn");
        m_fillColorBtn->setFixedSize(18, 18);
        m_fillColorBtn->setStyleSheet(colorPickerBtnStyle(m_fillColor.name()));
        m_fillColorBtn->setToolTip("Choose fill color");
        grid->addWidget(m_fillColorBtn, row, 1);

        m_fillSlider = new GuardedSlider(Qt::Horizontal);
        m_fillSlider->setRange(0, 100);
        m_fillSlider->setValue(70);
        m_fillSlider->setObjectName("displayFftFillSlider");
        applyPrimarySliderStyle(m_fillSlider);
        grid->addWidget(m_fillSlider, row, 2);

        m_fillLabel = new QLabel("70");
        m_fillLabel->setStyleSheet(valStyle);
        reserveValueColumnLabel(m_fillLabel);
        m_fillLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(m_fillLabel, row, 3);
        ++row;

        connect(m_fillSlider, &QSlider::valueChanged, this, [this](int v) {
            m_fillLabel->setText(QString::number(v));
            emit fftFillAlphaChanged(v / 100.0f);
        });
        connect(m_fillColorBtn, &QPushButton::clicked, this, [this] {
            QColor c = QColorDialog::getColor(m_fillColor, this, "FFT Fill Color",
                                               QColorDialog::DontUseNativeDialog);
            if (c.isValid()) {
                m_fillColor = c;
                m_fillColorBtn->setStyleSheet(colorPickerBtnStyle(c.name()));
                emit fftFillColorChanged(c);
            }
        });
    }

    // ── Noise Floor reference line ────────────────────────────────────────
    // ANAN port (build 199): the floor tracking is always on (no Auto button)
    // and the slider is the height of the floor line above the bottom, so its
    // minimum puts the floor at the bottom. The widget keeps "% from top":
    // position = 100 - slider value. No NF Range row (the radio-side range).
    makeRow("FFT Floor:", 1, 99, 100 - 75, m_floorSlider, m_floorLabel);
    m_floorSlider->setObjectName("displayNoiseFloorSlider");
    connect(m_floorSlider, &QSlider::valueChanged, this, [this](int v) {
        m_floorLabel->setText(QString::number(v));
        emit noiseFloorPositionChanged(100 - v);
    });

    makeHeader("WATERFALL");

    // NB Blank + Off/On. ANAN port (build 201): the row is one unaveraged
    // FFT frame and the blanker tests its median (the noise floor); the slider
    // is the rise above the last 32 rows that marks an impulse, 0.2 dB per step
    // (1..19 dB, default 3). See WaterfallImpulseBlanker.h.
    makeRowWithBtn("NB Blank:", 5, 95, 15, m_wfBlankerThreshSlider, m_wfBlankerThreshLabel,
                   m_wfBlankerBtn, "Off");
    m_wfBlankerThreshSlider->setObjectName("displayWfBlankerThreshSlider");
    m_wfBlankerBtn->setObjectName("displayWfBlankerBtn");
    m_wfBlankerBtn->setToolTip("Hides impulse noise in the waterfall: a row whose noise floor jumps "
                               "above the recent rows is lowered back to their floor; signals stay.");
    m_wfBlankerThreshLabel->setText(blankerMarginText(15));
    connect(m_wfBlankerBtn, &QPushButton::toggled, this, [this](bool on) {
        m_wfBlankerBtn->setText(on ? "On" : "Off");
        emit wfBlankerEnabledChanged(on);
    });
    connect(m_wfBlankerThreshSlider, &QSlider::valueChanged, this, [this](int v) {
        float t = 1.0f + v / 100.0f;
        m_wfBlankerThreshLabel->setText(blankerMarginText(v));
        emit wfBlankerThresholdChanged(t);
    });

    // ANAN fork build 379: the waterfall's own average, as Thetis has
    // (Hl2Backend::waterfallSource). On: each row is an average of the FFT
    // frames over about the time set, so the noise is a narrow band and the
    // black level can sit right above it without taking the weak signals.
    {
        QSlider* avgSlider = nullptr;
        QLabel* avgLabel = nullptr;
        QPushButton* avgBtn = nullptr;
        auto& ui = AetherSDR::anan::AnanUiState::instance();
        makeRowWithBtn("WF Average:", 2, 50, ui.wfAverageMs / 10, avgSlider, avgLabel, avgBtn,
                       ui.wfAverage ? "On" : "Off");
        avgSlider->setObjectName("displayWfAverageSlider");
        avgBtn->setObjectName("displayWfAverageBtn");
        avgBtn->setChecked(ui.wfAverage);
        avgBtn->setToolTip("Averages the waterfall over the time set (the panadapter's FFT AVG does not "
                           "reach the waterfall). The noise becomes even, so Black Level can be raised "
                           "to the noise without losing weak signals. Off: every row is one FFT frame.");
        avgLabel->setText(QStringLiteral("%1 ms").arg(ui.wfAverageMs));
        connect(avgBtn, &QPushButton::toggled, this, [avgBtn](bool on) {
            avgBtn->setText(on ? "On" : "Off");
            AetherSDR::anan::AnanUiState::instance().wfAverage = on;
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("AnanWfAverage"), on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
        });
        connect(avgSlider, &QSlider::valueChanged, this, [avgLabel](int v) {
            const int ms = v * 10;
            avgLabel->setText(QStringLiteral("%1 ms").arg(ms));
            AetherSDR::anan::AnanUiState::instance().wfAverageMs = ms;
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("AnanWfAverageMs"), ms);
            st.save();
        });
    }

    // Black + Auto.  Single slider with two roles depending on AUTO state:
    //   AUTO off → manual black-level (0..100), value persists in
    //              m_blackManualValue and emits wfBlackLevelChanged.
    //   AUTO on  → noise-floor offset (0..100, 50 = noise floor), value
    //              persists in m_blackAutoOffsetValue and emits
    //              wfAutoBlackOffsetChanged.
    // ANAN port (build 200): no Off/SW/HW button. The mode is always SW (the
    // client-side noise-floor estimate), so the full-width slider is always
    // the offset from the noise floor (50 = at the floor). m_autoBlackBtn
    // stays null; every use checks it.
    makeRow("Black Level:", 0, 100, 50, m_blackSlider, m_blackLabel,
            &m_blackTitleLabel);
    m_blackSlider->setObjectName("displayBlackLevelSlider");
    connect(m_blackSlider, &QSlider::valueChanged, this, [this](int v) {
        m_blackLabel->setText(m_kiwiWaterfallControlMode
            ? kiwiWaterfallDbText(v)
            : QString::number(v));
        if (m_kiwiWaterfallControlMode) {
            clearKiwiWaterfallAutoButtonState();
            emit kiwiWaterfallMinChanged(v);
            return;
        }
        if (m_autoBlackMode != 0) {      // Auto-C / Auto-R → bias the offset
            m_blackAutoOffsetValue = v;
            emit wfAutoBlackOffsetChanged(v);
        } else {                         // Off → manual black level
            m_blackManualValue = v;
            emit wfBlackLevelChanged(v);
        }
    });
    applyAutoBlackMode(m_autoBlackMode, /*emitSignals=*/false);  // initial label/slider role

    // Gain
    makeRow("WtrFall Gain:", 0, 100, 50, m_gainSlider, m_gainLabel,
            &m_gainTitleLabel);
    m_gainSlider->setObjectName("displayWfGainSlider");
    connect(m_gainSlider, &QSlider::valueChanged, this, [this](int v) {
        m_gainLabel->setText(m_kiwiWaterfallControlMode
            ? kiwiWaterfallDbText(v)
            : QString::number(v));
        if (m_kiwiWaterfallControlMode) {
            clearKiwiWaterfallAutoButtonState();
            emit kiwiWaterfallMaxChanged(v);
            return;
        }
        emit wfColorGainChanged(v);
    });

    // Brightness (build 265): the palette's gamma, 50 = linear. Black Level
    // moves the black point, Gain the range; this brightens or darkens the
    // levels between them without moving either end.
    makeRow("WtrFall Bright:", 0, 100, 50, m_wfBrightSlider, m_wfBrightLabel);
    m_wfBrightSlider->setObjectName("displayWfBrightnessSlider");
    m_wfBrightSlider->setToolTip("Waterfall brightness. Higher values brighten weak and medium "
                                 "signals; the black noise floor and the strongest signals stay. "
                                 "50 = unchanged.");
    connect(m_wfBrightSlider, &QSlider::valueChanged, this, [this](int v) {
        m_wfBrightLabel->setText(QString::number(v));
        emit wfBrightnessChanged(v);
    });

    // Rate
    {
        auto* lbl = new QLabel("WtrFall Rate:");
        lbl->setStyleSheet(labelStyle);
        grid->addWidget(lbl, row, 0);

        m_rateSlider = new WaterfallRateSlider;
        m_rateSlider->setRange(WF_RATE_SLIDER_MIN, WF_RATE_SLIDER_MAX);
        m_rateSlider->setValue(lineDurationToRateSliderValue(100));
        m_rateSlider->setObjectName("displayWfRateSlider");
        applyPrimarySliderStyle(m_rateSlider);
        grid->addWidget(m_rateSlider, row, 1, 1, 2);

        m_rateLabel = new QLabel(rateSliderLabelText(m_rateSlider->value()));
        m_rateLabel->setStyleSheet(valStyle);
        reserveValueColumnLabel(m_rateLabel);
        m_rateLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(m_rateLabel, row, 3);
        ++row;
    }
    m_rateSlider->setLayoutDirection(Qt::LeftToRight);
    m_rateSlider->setInvertedAppearance(false);
    m_rateSlider->setInvertedControls(false);
    connect(m_rateSlider, &QSlider::valueChanged, this, [this](int v) {
        if (m_kiwiWaterfallControlMode) {
            m_rateLabel->setText(kiwiWaterfallRateText(v));
            emit kiwiWaterfallRateChanged(v);
            return;
        }
        const int lineDurationMs = rateSliderValueToLineDuration(v);
        m_rateLabel->setText(rateSliderLabelText(v));
        emit wfLineDurationChanged(lineDurationMs);
    });

    makeHeader("BACKGROUND");

    // ── Background row: Choose / Clear / Off, opacity + colour swatch below ─
    // Layout:  "Background:"   [Choose...]  [Clear]  [Off]
    //          "BG Opacity:"   [slider]
    //          "Color:"        [color swatch]
    // The colour swatch picks the solid fill that paints BENEATH the
    // background image — fade the BG Opacity slider to see this colour
    // bleed through.  Z-order in the spectrum area, bottom to top:
    //     [fill colour]  →  [bg image w/ opacity]  →  [FFT trace]
    {
        auto* lbl = new QLabel("Background:");
        lbl->setStyleSheet(labelStyle);
        grid->addWidget(lbl, row, 0);

        auto* bgBtn = new QPushButton("Choose...");
        bgBtn->setObjectName("displayBgChooseBtn");
        bgBtn->setFixedHeight(18);
        AetherSDR::ButtonStyles::apply(bgBtn, "overlay.display");
        connect(bgBtn, &QPushButton::clicked, this, [this] {
            emit backgroundImageRequested();
        });
        grid->addWidget(bgBtn, row, 1);

        auto* clearBtn = new QPushButton("Clear");
        clearBtn->setObjectName("displayBgClearBtn");
        clearBtn->setFixedHeight(18);
        AetherSDR::ButtonStyles::apply(clearBtn, "overlay.display");
        clearBtn->setToolTip("Revert to the default logo background.");
        connect(clearBtn, &QPushButton::clicked, this, [this] {
            emit backgroundImageCleared();
        });
        grid->addWidget(clearBtn, row, 2);

        auto* offBtn = new QPushButton("Off");
        offBtn->setObjectName("displayBgOffBtn");
        offBtn->setFixedHeight(18);
        AetherSDR::ButtonStyles::apply(offBtn, "overlay.display");
        offBtn->setToolTip("Turn the background off entirely (no image, just the fill colour).");
        connect(offBtn, &QPushButton::clicked, this, [this] {
            emit backgroundImageDisabled();
        });
        grid->addWidget(offBtn, row, 3);
        ++row;
    }

    // BG Opacity
    {
        auto* lbl = new QLabel("BG Opacity:");
        lbl->setStyleSheet(labelStyle);
        grid->addWidget(lbl, row, 0);
        m_bgOpacitySlider = new GuardedSlider(Qt::Horizontal);
        m_bgOpacitySlider->setRange(0, 100);
        m_bgOpacitySlider->setValue(80);
        m_bgOpacitySlider->setObjectName("displayBgOpacitySlider");
        applyPrimarySliderStyle(m_bgOpacitySlider);
        grid->addWidget(m_bgOpacitySlider, row, 1, 1, 2);
        m_bgOpacityLabel = new QLabel("80");
        m_bgOpacityLabel->setStyleSheet(valStyle);
        reserveValueColumnLabel(m_bgOpacityLabel);
        m_bgOpacityLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(m_bgOpacityLabel, row, 3);
        connect(m_bgOpacitySlider, &QSlider::valueChanged, this, [this](int v) {
            m_bgOpacityLabel->setText(QString::number(v));
            emit backgroundOpacityChanged(v);
        });
        ++row;
    }

    // ── Color row: fill-colour swatch on its own row below the buttons ──────
    {
        auto* lbl = new QLabel("Color:");
        lbl->setStyleSheet(labelStyle);
        grid->addWidget(lbl, row, 0);

        m_bgFillColorBtn = new QPushButton;
        m_bgFillColorBtn->setObjectName("displayBgFillColorBtn");
        m_bgFillColorBtn->setFixedSize(18, 18);
        m_bgFillColorBtn->setToolTip("Solid fill colour painted beneath the background image");
        // Initial styling — overridden by syncExtraDisplaySettings once the
        // SpectrumWidget reports its loaded m_bgFillColor.
        m_bgFillColorBtn->setStyleSheet(
            "QPushButton { background: #0a0a14; border: 1px solid #2a3a4d; border-radius: 2px; }"
            "QPushButton:hover { border: 1px solid #00b4d8; }");
        connect(m_bgFillColorBtn, &QPushButton::clicked, this, [this] {
            // Seed the picker with the current swatch colour by parsing its
            // own background hex out of the inline stylesheet.
            QRegularExpression hexRe(QStringLiteral("background:\\s*(#[0-9a-fA-F]{6})"));
            QColor initial(QStringLiteral("#0a0a14"));
            const auto m = hexRe.match(m_bgFillColorBtn->styleSheet());
            if (m.hasMatch()) initial = QColor(m.captured(1));
            QColor chosen = QColorDialog::getColor(initial, this,
                QStringLiteral("Spectrum background fill"));
            if (chosen.isValid())
                emit backgroundFillColorChanged(chosen);
        });
        grid->addWidget(m_bgFillColorBtn, row, 1, Qt::AlignLeft);
        ++row;
    }

    makeHeader("APPEARANCE");

    // ── Freq Grid Spacing dropdown (#1390) ──────────────────────────────
    {
        auto* lbl = new QLabel("Grid:");
        lbl->setStyleSheet(labelStyle);
        grid->addWidget(lbl, row, 0);
        m_freqGridSpacingCmb = new QComboBox;
        m_freqGridSpacingCmb->setObjectName("displayGridSpacingCombo");
        m_freqGridSpacingCmb->setFixedHeight(18);
        applyComboStyle(m_freqGridSpacingCmb);
        m_freqGridSpacingCmb->addItem("Auto", 0);
        for (int khz : {1, 2, 5, 10, 25, 50, 100})
            m_freqGridSpacingCmb->addItem(QString("%1 kHz").arg(khz), khz);
        grid->addWidget(m_freqGridSpacingCmb, row, 1, 1, 3);
        connect(m_freqGridSpacingCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int idx) {
            emit freqGridSpacingChanged(m_freqGridSpacingCmb->itemData(idx).toInt());
        });
        ++row;
    }

    // ── Freq scale text size dropdown (#3501) ───────────────────────────
    {
        auto* lbl = new QLabel("Scale text:");
        lbl->setStyleSheet(labelStyle);
        grid->addWidget(lbl, row, 0);
        m_freqScaleFontCmb = new QComboBox;
        m_freqScaleFontCmb->setObjectName("displayScaleTextCombo");
        m_freqScaleFontCmb->setFixedHeight(18);
        applyComboStyle(m_freqScaleFontCmb);
        for (int pt : {8, 9, 10, 11, 12, 14})
            m_freqScaleFontCmb->addItem(QString("%1 pt").arg(pt), pt);
        grid->addWidget(m_freqScaleFontCmb, row, 1, 1, 3);
        connect(m_freqScaleFontCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int idx) {
            emit freqScaleFontPtChanged(m_freqScaleFontCmb->itemData(idx).toInt());
        });
        ++row;
    }

    // ── Scheme dropdown ───────────────────────────────────────────────────
    {
        auto* lbl = new QLabel("Scheme:");
        lbl->setStyleSheet(labelStyle);
        grid->addWidget(lbl, row, 0);
        m_colorSchemeCmb = new QComboBox;
        m_colorSchemeCmb->setObjectName("displayColorSchemeCombo");
        m_colorSchemeCmb->setFixedHeight(18);
        applyComboStyle(m_colorSchemeCmb);
        for (int i = 0; i < static_cast<int>(WfColorScheme::Count); ++i)
            m_colorSchemeCmb->addItem(wfSchemeName(static_cast<WfColorScheme>(i)));
        grid->addWidget(m_colorSchemeCmb, row, 1, 1, 3);
        connect(m_colorSchemeCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int idx) { emit wfColorSchemeChanged(idx); });
        ++row;
    }

    makeHeader("3D VIEW");

    // ── Spectrum render mode (2D waterfall vs 3DSS) ───────────────────────
    {
        auto* lbl = new QLabel("Spectrum:");
        lbl->setStyleSheet(labelStyle);
        grid->addWidget(lbl, row, 0);
        m_renderModeCmb = new QComboBox;
        m_renderModeCmb->setObjectName("spectrumRenderModeCombo");  // bridge-addressable
        m_renderModeCmb->setFixedHeight(18);
        applyComboStyle(m_renderModeCmb);
        m_renderModeCmb->addItem("2D Waterfall");       // SpectrumRenderMode::Mode2D
        m_renderModeCmb->addItem("3D Stacked Trace");   // SpectrumRenderMode::Mode3D
        m_renderModeCmb->setToolTip(
            "2D: FFT trace + waterfall.\n"
            "3D: perspective stacked-trace spectrum stream.");
        grid->addWidget(m_renderModeCmb, row, 1, 1, 3);
        connect(m_renderModeCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int idx) { emit spectrumRenderModeChanged(idx); });
        ++row;
    }

    // ── 3D floor depth — how far below the noise floor to surface (dB) ────
    makeRow("3D Floor:", 0, 24, 0, m_dssFloorSlider, m_dssFloorLabel);
    if (m_dssFloorSlider) {
        m_dssFloorSlider->setObjectName("dssFloorDepthSlider");
        // Build 292: the 3D waterfall's own black point.
        m_dssFloorSlider->setToolTip(
            "3D floor: how many dB below the noise the 3D surface starts.\n"
            "0 = the noise sits on the baseline; higher = the noise rises\n"
            "and takes colour. Independent of the waterfall's Black Level.");
    }
    connect(m_dssFloorSlider, &QSlider::valueChanged, this, [this](int v) {
        if (m_dssFloorLabel) m_dssFloorLabel->setText(QString::number(v));
        emit dssFloorDepthChanged(v);
    });

    // ── 3D gain — how far down the strength range the colormap reaches ────
    makeRow("3D Gain:", 0, 100, 70, m_dssGainSlider, m_dssGainLabel);
    if (m_dssGainSlider) {
        m_dssGainSlider->setObjectName("dssGainSlider");
        // Build 292: the 3D waterfall's own contrast.
        m_dssGainSlider->setToolTip(
            "3D gain: the level range from the floor to the full height and\n"
            "the top colour, 80 dB at 0 down to 10 dB at 100.\n"
            "Higher = more contrast. Independent of the waterfall's Gain.");
    }
    connect(m_dssGainSlider, &QSlider::valueChanged, this, [this](int v) {
        if (m_dssGainLabel) m_dssGainLabel->setText(QString::number(v));
        emit dssGainChanged(v);
    });

    // ── 3D span — how far the near rows overhang the plot edges ───────────
    // Caps how much of the radio's offscreen spectrum the surface may use to
    // close the empty wedges beside it. 100 spends everything available, so a
    // source that ships no overhang is unaffected at any setting.
    // Build 292: this slider is now "3D Height" (the 3D waterfall places its
    // bars by their own frequencies, so it needs no overhang control).
    makeRow("3D Height:", 0, 100, 51, m_dssRowSpanSlider, m_dssRowSpanLabel,
            &m_dssRowSpanTitle);
    if (m_dssRowSpanSlider) {
        m_dssRowSpanSlider->setObjectName("dssRowSpanSlider");
        m_dssRowSpanSlider->setAccessibleName(tr("3D Height"));
        m_dssRowSpanSlider->setAccessibleDescription(
            tr("Height of the 3D surface at full level."));
        // Tooltip text lives in setDssRowSpanSupported() so the enabled and
        // unavailable wordings cannot drift apart.
        m_dssRowSpanSupported = false;
        setDssRowSpanSupported(true);
    }
    connect(m_dssRowSpanSlider, &QSlider::valueChanged, this, [this](int v) {
        if (m_dssRowSpanLabel) {
            m_dssRowSpanLabel->setText(QString::number(v));
        }
        emit dssRowSpanChanged(v);
    });

    makeHeader("SYSTEM");

    // ── Render GPU (multi-GPU systems only) ───────────────────────────────
    // First control under SYSTEM: the graphics adapter can't be switched under
    // a live context, so the choice is persisted and applied on the next launch
    // (GpuSelector reads it before QApplication).  Hidden entirely on single-GPU
    // systems.
    if (GpuSelector::hasMultiple()) {
        auto* lbl = new QLabel("GPU:");
        lbl->setStyleSheet(labelStyle);
        grid->addWidget(lbl, row, 0);
        m_gpuCombo = new QComboBox;
        m_gpuCombo->setObjectName("displayGpuCombo");
        m_gpuCombo->setFixedHeight(18);
        applyComboStyle(m_gpuCombo);
        const QString savedId = GpuSelector::savedChoiceId();
        for (const GpuInfo& g : GpuSelector::available()) {
            QString label = g.name;
            if (!g.selectable) {
                label += "  — disabled (#1921)";
            } else if (g.experimental) {
                label += "  (experimental)";
            }
            m_gpuCombo->addItem(label, g.id);
            const int idx = m_gpuCombo->count() - 1;
            if (!g.selectable) {
                // Present-but-unsafe (Windows iGPU → #1921): show it greyed so
                // users understand why the discrete GPU is forced, but block it.
                if (auto* model = qobject_cast<QStandardItemModel*>(m_gpuCombo->model())) {
                    if (QStandardItem* item = model->item(idx)) {
                        item->setFlags(item->flags() & ~Qt::ItemIsEnabled);
                    }
                }
                m_gpuCombo->setItemData(
                    idx, "Integrated rendering crashes during panadapter "
                         "reparenting (#1921); the discrete GPU is used instead.",
                    Qt::ToolTipRole);
            } else if (g.experimental) {
                m_gpuCombo->setItemData(
                    idx, "This adapter-selection path isn't hardware-verified yet.",
                    Qt::ToolTipRole);
            }
            if (g.id == savedId && g.selectable) {
                m_gpuCombo->setCurrentIndex(idx);
            }
        }
        m_gpuCombo->setToolTip(
            "Render GPU for the spectrum/waterfall. Takes effect on the next "
            "launch — the graphics adapter can't be switched while running.");
        grid->addWidget(m_gpuCombo, row, 1, 1, 3);
        ++row;

        auto* gpuNote = new QLabel("Restart to apply");
        gpuNote->setStyleSheet("QLabel { color: #6a7a8a; font-size: 9px; border: none; }");
        gpuNote->setVisible(false);
        grid->addWidget(gpuNote, row, 1, 1, 3);
        ++row;

        connect(m_gpuCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this, gpuNote](int idx) {
            if (!m_gpuCombo) return;
            GpuSelector::saveChoiceId(m_gpuCombo->itemData(idx).toString());
            gpuNote->setVisible(true);   // surface the restart requirement once changed
        });
    }

    // ── Whole-panel actions: Clone to all Pans, then Reset to Defaults ────
    // Clone sits directly above Reset because both act on the panel as a whole,
    // and Clone is the constructive counterpart — it takes the look the operator
    // just built here and applies it everywhere, instead of throwing it away.
    //
    // Both are styled through ONE setStyleSheet() call over the pair. They are
    // full-width action buttons sharing btnStyle exactly, so a second call site
    // would add nothing but a place for the two to drift apart — and the
    // hardcoded-colour ratchet counts call sites, not colours.
    {
        m_cloneToAllPansBtn = new QPushButton("Clone to all Pans");
        m_cloneToAllPansBtn->setObjectName("displayCloneToAllPansBtn");
        m_cloneToAllPansBtn->setToolTip(
            "Copy every Display setting on this panadapter — trace, waterfall, "
            "background, appearance and 3D view — onto all other open "
            "panadapters.");
        m_cloneToAllPansBtn->setAccessibleName(tr("Clone display settings to all panadapters"));
        m_cloneToAllPansBtn->setAccessibleDescription(
            tr("Applies this panadapter's Display panel settings to every other "
               "open panadapter."));
        connect(m_cloneToAllPansBtn, &QPushButton::clicked, this, [this] {
            emit displaySettingsCloneRequested();
        });

        auto* resetBtn = new QPushButton("Reset to Defaults");
        resetBtn->setObjectName("displayResetBtn");
        resetBtn->setToolTip("Reset all display settings to their default values");
        connect(resetBtn, &QPushButton::clicked, this, [this] {
            emit displaySettingsReset();
        });

        for (QPushButton* actionBtn : {m_cloneToAllPansBtn, resetBtn}) {
            AetherSDR::ButtonStyles::apply(actionBtn, "overlay.display");
            grid->addWidget(actionBtn, row, 0, 1, 4);
            ++row;
        }
    }

    // Display panel tooltips
    setFftAverageDescriptions({}, {});
    if (m_fpsSlider) m_fpsSlider->setToolTip("FFT refresh rate in frames per second.");
    m_fillSlider->setToolTip("Opacity of the spectrum fill area below the trace.");
    if (m_heatMapBtn) m_heatMapBtn->setToolTip("Colors the spectrum trace by signal strength instead of a single color.");
    if (m_showGridBtn) m_showGridBtn->setToolTip("Show or hide the frequency and dB grid lines on the panadapter.");
    m_gainSlider->setToolTip("Waterfall color gain. Higher values brighten weak signals.");
    m_blackSlider->setToolTip("Waterfall black level. Decrease to darken the noise floor.");
    if (m_autoBlackBtn) m_autoBlackBtn->setToolTip("Automatically adjusts the waterfall black level to match the current noise floor.");
    m_rateSlider->setToolTip("Waterfall rate. 1% = slowest; 100% = fastest.");
    if (m_wfBlankerThreshSlider) m_wfBlankerThreshSlider->setToolTip("How far (dB) a row's noise floor must jump above the recent rows to be blanked. Lower blanks more.");
    if (m_freqGridSpacingCmb) m_freqGridSpacingCmb->setToolTip("Frequency grid line spacing. Auto adapts to the current span.");
    if (m_freqScaleFontCmb) m_freqScaleFontCmb->setToolTip("Text size of the frequency scale labels. The scale strip grows to fit larger sizes.");
    if (m_colorSchemeCmb) m_colorSchemeCmb->setToolTip("Selects the waterfall color palette.");
    if (m_bgOpacitySlider) m_bgOpacitySlider->setToolTip("Opacity of the background image overlay.");
    if (m_floorEnableBtn) m_floorEnableBtn->setToolTip("Shows a noise floor reference line on the spectrum display.");
    if (m_floorSlider) m_floorSlider->setToolTip("Height of the noise floor line above the bottom of the spectrum (%). The display range follows the noise floor automatically.");

    // No adjustSize() here: toggleDisplayPanel() sizes the panel from the
    // scroll content's hint (clamped to the parent) on every show.
}

// Apply a 3-way auto-black mode to the single cycle button + shared Black slider.
//   0 = Off    → manual black level
//   1 = SW → AetherSDR client-side (software) noise-floor estimate
//   2 = HW → radio's per-tile (hardware) auto-black level (FlexLib AutoBlackLevel)
// The button highlights in either Auto mode and shows the mode name; the slider
// swaps between its manual and auto-offset roles.  When emitSignals is true (a
// user click) it drives the on/off + client/radio-source signals plus the
// matching slider-value signal so the renderer and radio both update.
int SpectrumOverlayMenu::effectiveAutoBlackMode() const
{
    // m_autoBlackMode is the operator's stored INTENT and may legitimately hold
    // HW while attached to a radio that has none; this is that intent masked by
    // the capability. See gui/AutoBlackMode.h — the arithmetic lives there
    // because this class cannot be linked into a test on its own.
    return AutoBlackMode::effective(m_autoBlackMode,
                                    m_radioSideAutoBlackAvailable);
}

void SpectrumOverlayMenu::setRadioSideAutoBlackAvailable(bool available)
{
    if (m_radioSideAutoBlackAvailable == available) {
        return;
    }
    m_radioSideAutoBlackAvailable = available;
    // Intent is NOT rewritten here and no wf* signal is emitted — those reach
    // SpectrumWidget::setWfAutoBlackRadioSide, which writes AppSettings, and a
    // capability is not a choice the operator made. Coercing through them meant
    // one session on an HL2 permanently deleted a Flex user's HW preference.
    // MainWindow applies the same mask to the widget and to the radio push; all
    // this has to do is re-render the button. (#4606)
    applyAutoBlackMode(m_autoBlackMode, /*emitSignals=*/false);
}

void SpectrumOverlayMenu::applyAutoBlackMode(int mode, bool emitSignals)
{
    // Intent keeps the full 0..2 range even while HW is masked off, so coming
    // back to a Flex restores HW without the operator re-selecting it.
    m_autoBlackMode = AutoBlackMode::clampIntent(mode);
    mode = effectiveAutoBlackMode();
    const bool autoOn    = (mode != 0);
    const bool radioSide = (mode == 2);

    // While a pan displays KiwiSDR, the button is a one-shot "Auto" and the slider
    // is the Kiwi floor in dBm (-260..29); the Off/SW/HW cycle must not write its
    // label or 0..100 offset into them. Guarded here at the mutation so every
    // caller (including setRadioSideAutoBlackAvailable, #4606) gets it.
    const bool ownsWidgets =
        AutoBlackMode::ownsSharedWidgets(m_kiwiWaterfallControlMode);
    if (m_autoBlackBtn && ownsWidgets) {
        QSignalBlocker bb(m_autoBlackBtn);
        m_autoBlackBtn->setCheckable(true);
        m_autoBlackBtn->setChecked(autoOn);   // highlight in either Auto mode
        // SW = client-side (software) estimate, HW = radio's (hardware) level —
        // short labels that fit the compact button.
        m_autoBlackBtn->setText(mode == 0 ? "Off" : mode == 1 ? "SW" : "HW");
        m_autoBlackBtn->setToolTip(m_radioSideAutoBlackAvailable
            ? QStringLiteral(
                "Waterfall auto-black (click to cycle):\n"
                "Off = manual black level\n"
                "SW = client-side noise-floor estimate (software)\n"
                "HW = radio's per-tile auto-black level (hardware)")
            : QStringLiteral(
                "Waterfall auto-black (click to cycle):\n"
                "Off = manual black level\n"
                "SW = client-side noise-floor estimate (software)\n"
                "This radio computes no black level of its own, so there is no "
                "hardware option."));
        // Kept in step with the tooltip so the two cannot disagree about whether
        // HW exists.
        m_autoBlackBtn->setAccessibleDescription(m_radioSideAutoBlackAvailable
            ? tr("Cycles the waterfall auto-black mode: off (manual black "
                 "level), software noise-floor estimate, or hardware level.")
            : tr("Cycles the waterfall auto-black mode: off (manual black "
                 "level) or software noise-floor estimate. This radio "
                 "computes no black level of its own."));
    }
    if (m_blackSlider && ownsWidgets) {
        QSignalBlocker bs(m_blackSlider);
        const int v = autoOn ? m_blackAutoOffsetValue : m_blackManualValue;
        m_blackSlider->setValue(v);
        if (m_blackLabel) m_blackLabel->setText(QString::number(v));
        m_blackSlider->setToolTip(autoOn
            ? "Auto-black target offset. 50 = at noise floor; lower = darker, higher = lighter."
            : "Waterfall black level. Decrease to darken the noise floor.");
        m_blackSlider->setAccessibleName(autoOn
            ? tr("Waterfall auto-black offset")
            : tr("Waterfall black level"));
        m_blackSlider->setAccessibleDescription(autoOn
            ? tr("Sets the target offset from the measured noise floor.")
            : tr("Sets the manual waterfall black level."));
    }
    if (emitSignals) {
        emit wfAutoBlackChanged(autoOn);
        emit wfAutoBlackSourceChanged(radioSide);
        if (autoOn) emit wfAutoBlackOffsetChanged(m_blackAutoOffsetValue);
        else        emit wfBlackLevelChanged(m_blackManualValue);
    }
}

void SpectrumOverlayMenu::setFftAverageDescriptions(const QString& average, const QString& weighted)
{
    if (m_avgSlider) {
        m_avgSlider->setToolTip(average.isEmpty()
            ? tr("FFT frame averaging. Higher values smooth the spectrum trace but reduce time resolution.")
            : average);
        m_avgSlider->setAccessibleDescription(average);
    }
    if (m_weightedAvgBtn) {
        m_weightedAvgBtn->setToolTip(weighted.isEmpty()
            ? tr("Log Avg on: the frames are averaged in dB. The noise reads about 2.5 dB lower and grassier.\n"
                 "Off: power average. The noise reads at its true level, matching the noise floor line and the S-meter.")
            : weighted);
        m_weightedAvgBtn->setAccessibleDescription(weighted);
    }
}

void SpectrumOverlayMenu::syncDisplaySettings(int avg, int fps, int fillPct,
                                               bool weightedAvg, const QColor& fillColor,
                                               int gain, int black, bool autoBlack,
                                               int autoBlackOffset, int rate,
                                               int floorPos, bool floorEnable,
                                               bool heatMap, int colorScheme,
                                               bool showGrid,
                                               float lineWidth,
                                               bool autoBlackRadioSide,
                                               int renderMode,
                                               int dssFloorDepth,
                                               int dssGain,
                                               const QColor& lineColor,
                                               int dssRowSpan)
{
    if (!m_avgSlider) return;  // panel not built yet

    QSignalBlocker b1(m_avgSlider), b2(m_fpsSlider), b3(m_fillSlider),
                   b4(m_weightedAvgBtn), b5(m_gainSlider), b6(m_blackSlider),
                   b7(m_autoBlackBtn), b8(m_rateSlider);

    setKiwiWaterfallControlMode(false);

    m_avgSlider->setValue(avg);
    m_avgLabel->setText(QString::number(avg));
    if (m_fpsSlider) {
        m_fpsSlider->setValue(fps);
        m_fpsLabel->setText(QString::number(fps));
    }
    m_fillSlider->setValue(fillPct);
    m_fillLabel->setText(QString::number(fillPct));
    m_weightedAvgBtn->setChecked(weightedAvg);
    m_fillColor = fillColor;
    m_fillColorBtn->setStyleSheet(colorPickerBtnStyle(fillColor.name()));
    m_lineColor = lineColor;
    if (m_lineColorBtn)
        m_lineColorBtn->setStyleSheet(colorPickerBtnStyle(lineColor.name()));
    m_gainSlider->setValue(gain);
    m_gainLabel->setText(QString::number(gain));
    m_blackManualValue     = black;
    m_blackAutoOffsetValue = autoBlackOffset;
    // Reflect the persisted 3-way auto-black mode on the cycle button + slider.
    // (m_blackManualValue / m_blackAutoOffsetValue were just set above; the
    // helper picks the right one for the mode and updates the label/tooltip.)
    // ANAN port (build 200): always SW (no mode button).
    Q_UNUSED(autoBlack);
    Q_UNUSED(autoBlackRadioSide);
    const int abMode = 1;
    applyAutoBlackMode(abMode, /*emitSignals=*/false);
    syncWfLineDuration(rate);

    if (m_floorSlider) {
        QSignalBlocker bf(m_floorSlider);
        const int height = 100 - std::clamp(floorPos, 1, 99);
        m_floorSlider->setValue(height);
        m_floorLabel->setText(QString::number(height));
        Q_UNUSED(floorEnable);   // always on (build 199)
    }
    if (m_heatMapBtn) {
        QSignalBlocker bh(m_heatMapBtn);
        m_heatMapBtn->setChecked(heatMap);
    }
    if (m_showGridBtn) {
        QSignalBlocker bg(m_showGridBtn);
        m_showGridBtn->setChecked(showGrid);
    }
    if (m_lineWidthSlider) {
        QSignalBlocker blw(m_lineWidthSlider);
        int sliderVal = std::clamp(static_cast<int>(lineWidth / 0.5f), 0, 10);
        m_lineWidthSlider->setValue(sliderVal);
        m_lineWidthLabel->setText(sliderVal == 0 ? "Off" : QString::number(sliderVal * 0.5f, 'f', 1));
    }
    if (m_colorSchemeCmb) {
        QSignalBlocker bc(m_colorSchemeCmb);
        m_colorSchemeCmb->setCurrentIndex(colorScheme);
    }
    if (m_renderModeCmb) {
        QSignalBlocker br(m_renderModeCmb);
        m_renderModeCmb->setCurrentIndex(renderMode);
    }
    if (m_dssFloorSlider) {
        QSignalBlocker bf(m_dssFloorSlider);
        m_dssFloorSlider->setValue(dssFloorDepth);
        if (m_dssFloorLabel) m_dssFloorLabel->setText(QString::number(dssFloorDepth));
    }
    if (m_dssGainSlider) {
        QSignalBlocker bc(m_dssGainSlider);
        m_dssGainSlider->setValue(dssGain);
        if (m_dssGainLabel) m_dssGainLabel->setText(QString::number(dssGain));
    }
    if (m_dssRowSpanSlider) {
        QSignalBlocker bs(m_dssRowSpanSlider);
        m_dssRowSpanSlider->setValue(dssRowSpan);
        if (m_dssRowSpanLabel) {
            m_dssRowSpanLabel->setText(QString::number(dssRowSpan));
        }
    }
}

void SpectrumOverlayMenu::setDssRowSpanSupported(bool supported)
{
    if (!m_dssRowSpanSlider || m_dssRowSpanSupported == supported) {
        return;
    }
    m_dssRowSpanSupported = supported;
    m_dssRowSpanSlider->setEnabled(supported);
    if (m_dssRowSpanLabel) {
        m_dssRowSpanLabel->setEnabled(supported);
    }
    if (m_dssRowSpanTitle) {
        m_dssRowSpanTitle->setEnabled(supported);
    }
    m_dssRowSpanSlider->setToolTip(supported
        ? QStringLiteral(
              "3D height: how tall a signal at the top of the 3D gain range\n"
              "stands, from 0.10 to 0.80 of the plot height (51 = 0.46).")
        : QStringLiteral(
              "Unavailable: the 3D view is on the CPU fallback, which always "
              "draws\nthe narrowing trapezoid. The GPU mesh path this control "
              "drives\nneeds float (RGBA16F) textures, which this system's "
              "graphics\ndriver does not report."));
}

void SpectrumOverlayMenu::setKiwiWaterfallControlMode(bool kiwiMode)
{
    m_kiwiWaterfallControlMode = kiwiMode;
    std::optional<QSignalBlocker> gainBlocker;
    std::optional<QSignalBlocker> blackBlocker;
    std::optional<QSignalBlocker> rateBlocker;
    std::optional<QSignalBlocker> autoBlocker;
    if (m_gainSlider) {
        gainBlocker.emplace(m_gainSlider);
    }
    if (m_blackSlider) {
        blackBlocker.emplace(m_blackSlider);
    }
    if (m_rateSlider) {
        rateBlocker.emplace(m_rateSlider);
    }
    if (m_autoBlackBtn) {
        autoBlocker.emplace(m_autoBlackBtn);
    }
    if (m_gainTitleLabel) {
        m_gainTitleLabel->setText(kiwiMode
            ? QStringLiteral("WF Ceiling:")
            : QStringLiteral("WtrFall Gain:"));
    }
    if (m_blackTitleLabel) {
        m_blackTitleLabel->setText(kiwiMode
            ? QStringLiteral("WF Floor:")
            : QStringLiteral("Black Level:"));
    }
    if (m_gainSlider) {
        m_gainSlider->setRange(kiwiMode ? -259 : 0, kiwiMode ? 30 : 100);
        m_gainSlider->setToolTip(kiwiMode
            ? "KiwiSDR waterfall ceiling dBm. Auto sets this from the row's 98th percentile plus 30 dB."
            : "Waterfall color gain.");
        m_gainSlider->setAccessibleName(kiwiMode
            ? tr("KiwiSDR waterfall ceiling")
            : tr("Waterfall color gain"));
        m_gainSlider->setAccessibleDescription(kiwiMode
            ? tr("Sets the maximum KiwiSDR waterfall display level in dBm.")
            : tr("Sets the waterfall color gain from 0 to 100."));
    }
    if (m_blackSlider) {
        m_blackSlider->setRange(kiwiMode ? -260 : 0, kiwiMode ? 29 : 100);
        m_blackSlider->setToolTip(kiwiMode
            ? "KiwiSDR waterfall floor dBm. Auto sets this from the median row level minus 10 dB."
            : (m_autoBlackBtn && m_autoBlackBtn->isChecked()
                   ? "Auto-black target offset. 50 = at noise floor; lower = darker, higher = lighter."
                   : "Waterfall black level. Decrease to darken the noise floor."));
        // Set the accessible name unconditionally in both modes (like the gain
        // and rate sliders) so a kiwi->flex switch never leaves a stale name.
        // The flex-mode name mirrors applyAutoBlackMode's auto-on/off wording;
        // applyAutoBlackMode still refreshes it as the mode cycles.
        if (kiwiMode) {
            m_blackSlider->setAccessibleName(tr("KiwiSDR waterfall floor"));
            m_blackSlider->setAccessibleDescription(
                tr("Sets the minimum KiwiSDR waterfall display level in dBm."));
        } else {
            const bool autoOn = (m_autoBlackMode != 0);
            m_blackSlider->setAccessibleName(autoOn
                ? tr("Waterfall auto-black offset")
                : tr("Waterfall black level"));
            m_blackSlider->setAccessibleDescription(autoOn
                ? tr("Sets the target offset from the measured noise floor.")
                : tr("Sets the manual waterfall black level."));
        }
    }
    if (m_rateSlider) {
        m_rateSlider->setRange(kiwiMode ? 0 : WF_RATE_SLIDER_MIN,
                               kiwiMode ? kKiwiSdrWaterfallRateMax
                                        : WF_RATE_SLIDER_MAX);
        m_rateSlider->setToolTip(kiwiMode
            ? "KiwiSDR waterfall rate. Auto follows the Flex waterfall rate."
            : "Waterfall rate.");
        m_rateSlider->setAccessibleName(kiwiMode
            ? tr("KiwiSDR waterfall rate")
            : tr("Waterfall rate"));
        m_rateSlider->setAccessibleDescription(kiwiMode
            ? tr("Zero follows the Flex waterfall rate; values 1 to 4 request a fixed KiwiSDR rate.")
            : tr("Sets the waterfall row update rate."));
    }
    if (m_autoBlackBtn) {
        m_autoBlackBtn->setToolTip(kiwiMode
            ? "Apply the KiwiSDR automatic waterfall floor and ceiling scale."
            : "Use the measured noise floor for waterfall black level.");
        // The non-Kiwi wording tracks the capability gate, like the tooltip:
        // announcing a hardware position a screen-reader user cannot reach is
        // worse than not mentioning it. (#4606)
        m_autoBlackBtn->setAccessibleDescription(kiwiMode
            ? tr("Applies the computed KiwiSDR waterfall floor and ceiling levels.")
            : (m_radioSideAutoBlackAvailable
                ? tr("Cycles the waterfall auto-black mode: off (manual black "
                     "level), software noise-floor estimate, or hardware level.")
                : tr("Cycles the waterfall auto-black mode: off (manual black "
                     "level) or software noise-floor estimate. This radio "
                     "computes no black level of its own.")));
        if (kiwiMode) {
            m_autoBlackBtn->setCheckable(true);
            m_autoBlackBtn->setText("Auto");
        } else {
            applyAutoBlackMode(m_autoBlackMode, /*emitSignals=*/false);
        }
    }
}

void SpectrumOverlayMenu::syncKiwiWaterfallSettings(int minDbm, int maxDbm,
                                                    bool autoScale, int rate)
{
    if (!m_gainSlider || !m_blackSlider || !m_rateSlider) {
        return;
    }

    const int clampedMin = std::clamp(minDbm, -260, 29);
    const int clampedMax = std::clamp(maxDbm, clampedMin + 1, 30);
    const int clampedRate = std::clamp(rate, 0, kKiwiSdrWaterfallRateMax);
    QSignalBlocker b1(m_gainSlider), b2(m_blackSlider),
                   b3(m_rateSlider), b4(m_autoBlackBtn);

    setKiwiWaterfallControlMode(true);

    m_gainSlider->setValue(clampedMax);
    m_gainLabel->setText(kiwiWaterfallDbText(clampedMax));
    m_blackSlider->setValue(clampedMin);
    m_blackLabel->setText(kiwiWaterfallDbText(clampedMin));
    if (m_autoBlackBtn)
        m_autoBlackBtn->setChecked(autoScale);
    m_rateSlider->setValue(clampedRate);
    m_rateLabel->setText(kiwiWaterfallRateText(clampedRate));
}

void SpectrumOverlayMenu::clearKiwiWaterfallAutoButtonState()
{
    if (!m_kiwiWaterfallControlMode || !m_autoBlackBtn) {
        return;
    }

    QSignalBlocker blocker(m_autoBlackBtn);
    m_autoBlackBtn->setChecked(false);
}

void SpectrumOverlayMenu::syncNoiseFloorPosition(int pos)
{
    if (!m_floorSlider) return;

    const int height = 100 - std::clamp(pos, 1, 99);   // build 199: inverted
    QSignalBlocker block(m_floorSlider);
    m_floorSlider->setValue(height);
    if (m_floorLabel) {
        m_floorLabel->setText(QString::number(height));
    }
}

void SpectrumOverlayMenu::syncPanProcessingSettings(int avg, int fps,
                                                     bool weightedAvg)
{
    if (!m_avgSlider || !m_weightedAvgBtn) {
        return;
    }

    const QSignalBlocker avgBlocker(m_avgSlider);
    const QSignalBlocker weightedBlocker(m_weightedAvgBtn);
    m_avgSlider->setValue(avg);
    m_avgLabel->setText(QString::number(avg));
    if (m_fpsSlider) {   // no FFT FPS row since build 199
        const QSignalBlocker fpsBlocker(m_fpsSlider);
        m_fpsSlider->setValue(fps);
        m_fpsLabel->setText(QString::number(fps));
    }
    m_weightedAvgBtn->setChecked(weightedAvg);
}

void SpectrumOverlayMenu::syncDssFloorDepth(int dB)
{
    if (!m_dssFloorSlider) {
        return;
    }

    const int clamped = std::clamp(dB, 0, 24);
    QSignalBlocker block(m_dssFloorSlider);
    m_dssFloorSlider->setValue(clamped);
    if (m_dssFloorLabel) {
        m_dssFloorLabel->setText(QString::number(clamped));
    }
}

void SpectrumOverlayMenu::syncWfBrightness(int brightness)
{
    if (!m_wfBrightSlider)
        return;
    QSignalBlocker b(m_wfBrightSlider);
    m_wfBrightSlider->setValue(brightness);
    m_wfBrightLabel->setText(QString::number(m_wfBrightSlider->value()));
}

void SpectrumOverlayMenu::syncWfLineDuration(int rate)
{
    if (!m_rateSlider || !m_rateLabel) {
        return;
    }
    if (m_kiwiWaterfallControlMode) {
        return;
    }

    QSignalBlocker blocker(m_rateSlider);
    const int sliderValue = lineDurationToRateSliderValue(rate);
    m_rateSlider->setValue(sliderValue);
    m_rateLabel->setText(rateSliderLabelText(sliderValue));
}

void SpectrumOverlayMenu::syncExtraDisplaySettings(bool blankerOn, float blankerThresh,
                                                    int bgOpacity,
                                                    int freqGridSpacingKhz,
                                                    const QColor& bgFillColor,
                                                    int freqScaleFontPt,
                                                    int fftSmoothing,
                                                    int fftDecombHz)
{
    if (m_decombHzSlider) {
        QSignalBlocker b(m_decombHzSlider);
        m_decombHzSlider->setValue(fftDecombHz);
        if (m_decombHzLabel)
            m_decombHzLabel->setText(offOrValueText(m_decombHzSlider->value()));
    }
    if (m_smoothSlider) {
        QSignalBlocker b(m_smoothSlider);
        m_smoothSlider->setValue(fftSmoothing);
        if (m_smoothLabel)
            m_smoothLabel->setText(offOrValueText(m_smoothSlider->value()));
    }
    if (m_freqGridSpacingCmb) {
        QSignalBlocker b(m_freqGridSpacingCmb);
        int idx = m_freqGridSpacingCmb->findData(freqGridSpacingKhz);
        if (idx >= 0) m_freqGridSpacingCmb->setCurrentIndex(idx);
        else          m_freqGridSpacingCmb->setCurrentIndex(0);  // Auto
    }
    if (m_freqScaleFontCmb) {
        QSignalBlocker b(m_freqScaleFontCmb);
        int idx = m_freqScaleFontCmb->findData(freqScaleFontPt);
        m_freqScaleFontCmb->setCurrentIndex(idx >= 0 ? idx : 0);  // 8 pt default
    }
    if (m_wfBlankerBtn) {
        QSignalBlocker b(m_wfBlankerBtn);
        m_wfBlankerBtn->setChecked(blankerOn);
        m_wfBlankerBtn->setText(blankerOn ? "On" : "Off");
    }
    if (m_wfBlankerThreshSlider) {
        QSignalBlocker b(m_wfBlankerThreshSlider);
        // Rounded: 1.15f - 1 is 0.1499..., which truncated to 14.
        int sliderVal = qRound((blankerThresh - 1.0f) * 100.0f);
        m_wfBlankerThreshSlider->setValue(sliderVal);
        if (m_wfBlankerThreshLabel)
            m_wfBlankerThreshLabel->setText(blankerMarginText(sliderVal));
    }
    if (m_bgOpacitySlider) {
        QSignalBlocker b(m_bgOpacitySlider);
        m_bgOpacitySlider->setValue(bgOpacity);
        if (m_bgOpacityLabel)
            m_bgOpacityLabel->setText(QString::number(bgOpacity));
    }
    if (m_bgFillColorBtn && bgFillColor.isValid()) {
        m_bgFillColorBtn->setStyleSheet(QStringLiteral(
            "QPushButton { background: %1; border: 1px solid #2a3a4d; border-radius: 2px; }"
            "QPushButton:hover { border: 1px solid #00b4d8; }").arg(bgFillColor.name()));
    }
}

void SpectrumOverlayMenu::toggleDisplayPanel()
{
    bool wasVisible = m_displayPanelVisible;
    hideAllSubPanels();
    if (!wasVisible) {
        m_displayPanelVisible = true;
        layoutDisplayPanel();
        m_displayPanel->raise();
        m_displayPanel->show();
        AetherSDR::ButtonStyles::apply(m_menuBtns[kBtnDisplay], "overlay.menu.active");
    }
}

void SpectrumOverlayMenu::layoutDisplayPanel()
{
    if (!m_displayPanel || !m_displayScroll || !m_displayScroll->widget()) {
        return;
    }

    // Size from the scroll content's hint — QScrollArea::sizeHint() is
    // font-metric-capped, not content-sized — then clamp to the current parent
    // height so short or subsequently resized windows scroll instead of clip.
    const QSize contentHint = m_displayScroll->widget()->sizeHint();
    const QWidget* host = m_displayPanel->parentWidget();
    const int hostHeight = host ? host->height() : contentHint.height() + 2;
    const int scrollBarExtent = m_displayPanel->style()->pixelMetric(
        QStyle::PM_ScrollBarExtent, nullptr, m_displayScroll);
    const QSize panelSize = constrainedDisplayPanelSize(
        contentHint, hostHeight - m_topLimit, scrollBarExtent);

    m_displayPanel->resize(panelSize);
    const int menuBottom = y() + height();
    const int panelY = constrainedDisplayPanelTop(
        menuBottom, panelSize.height(), hostHeight, m_topLimit);
    m_displayPanel->move(x() + width(), panelY);
}

// The slider shows the EFFECTIVE gain while the loop is armed, but is also how
// the operator sets the baseline; dragging it would store the new baseline yet
// echo back baseline-minus-held. So while Auto owns the gain the slider is a
// read-only readout; untick Auto to change the ceiling (#5354).
void SpectrumOverlayMenu::applyAutoRfGainToSlider(bool autoOn)
{
    if (!m_rfGainSlider) {
        return;
    }
    const bool armed = autoOn && m_autoRfGainCheck && m_autoRfGainCheck->isVisible();
    m_rfGainSlider->setEnabled(!armed);
    if (!armed) {
        applyRfGainRangeText();
        return;
    }
    // THE REASON ON THE ACCESSIBLE CHANNEL FIRST, then the tooltip: a tooltip
    // never reaches a screen reader (#5262 M3a doctrine, #4896), and
    // tools/check_a11y.py enforces the pairing within 12 lines.
    m_rfGainSlider->setAccessibleDescription(
        tr("Read-only while automatic RF gain is on. Shows what the radio is "
           "running: your setting minus whatever the automatic loop is holding "
           "down. Untick Auto to change it."));
    m_rfGainSlider->setToolTip(QStringLiteral(
        "RF Gain — read-only while Auto is on.\n"
        "This shows what the radio is running: your setting minus "
        "whatever Auto is holding down.\n"
        "Untick Auto to change it."));
}

// Both channels describe the range the backend published (setRfGainRange), so a
// radio whose range is not Flex's is not described as Flex's (#5943).
void SpectrumOverlayMenu::applyRfGainRangeText()
{
    const int low = m_rfGainSlider->minimum();
    const int high = m_rfGainSlider->maximum();
    const int step = m_rfGainSlider->singleStep();
    const QString unitWord = m_rfGainUnitSuffix.trimmed().isEmpty()
        ? QStringLiteral("step") : m_rfGainUnitSuffix.trimmed();
    m_rfGainSlider->setAccessibleDescription(
        tr("RF gain, %1 to %2 %3, in steps of %4.")
            .arg(low).arg(high).arg(unitWord).arg(step));
    m_rfGainSlider->setToolTip(
        QString("RF Gain: %1%2 to %3%4%2 (%5%2 steps)\n"
                "Range and step are reported by the radio.")
            .arg(low).arg(unitWord).arg(high > 0 ? "+" : "").arg(high).arg(step));
}

void SpectrumOverlayMenu::setAutoRfGainAvailable(bool available)
{
    // ANAN-100D port: no overload readout in this panel -- the panadapter
    // already shows the radio's overload warning.
    if (m_frontEndIndicator) {
        m_frontEndIndicator->setVisible(false);
    }
    if (m_autoRfGainCheck) {
        m_autoRfGainCheck->setVisible(available);
    }
    // A family that does not have the loop must never inherit a disabled
    // slider from one that did — a radio swap would otherwise leave the
    // operator's only gain control dead with nothing on screen explaining it.
    if (!available) {
        applyAutoRfGainToSlider(false);
        // And the box must not be hidden with a refusal still written on it.
        // The description and tooltip survive setVisible(false), so a swap to a
        // family with no loop would park the previous radio's declined text on
        // a control that reappears later belonging to something else.
        setAutoRfGainRefusalDescription(QString());
    }
}

void SpectrumOverlayMenu::setFrontEndOverload(const AetherSDR::FrontEndOverload& state)
{
    if (m_frontEndIndicator) {
        m_frontEndIndicator->setState(state);
    }
}

void SpectrumOverlayMenu::setAutoRfGainRefusalDescription(const QString& why)
{
    if (!m_autoRfGainCheck) {
        return;
    }
    // The accessible description (what just happened), not the name (what it is).
    // Empty clears it and restores the help tooltip, so a stale refusal is never
    // read over a control that has since armed (#5395).
    m_autoRfGainCheck->setAccessibleDescription(why);
    m_autoRfGainCheck->setToolTip(why.isEmpty() ? autoRfGainHelpToolTip() : why);
}

void SpectrumOverlayMenu::announceAutoRfGainRefusal(const QString& why)
{
    if (!m_autoRfGainCheck || why.isEmpty() || !QAccessible::isActive()) {
        return;
    }
    // Announced, because AT clients don't read a description that changes under
    // focus and the operator is still on the box. Polite so it queues. Kept apart
    // from setAutoRfGainRefusalDescription: every pan carries a copy of this
    // radio-wide control, so MainWindow announces once, on the active pan.
    QAccessibleAnnouncementEvent ev(m_autoRfGainCheck, why);
    ev.setPoliteness(QAccessible::AnnouncementPoliteness::Polite);
    QAccessible::updateAccessibility(&ev);
}

void SpectrumOverlayMenu::setAutoRfGainEnabled(bool on)
{
    if (!m_autoRfGainCheck) {
        return;
    }
    // Every route to "armed" passes through here (operator retry, Hl2Backend's
    // connect-time restore, MainWindow's capability push), so the stale refusal is
    // cleared here. It must precede the already-there return below: on a retry
    // the box is already checked, so that return fires.
    if (on) {
        setAutoRfGainRefusalDescription(QString());
    }
    if (m_autoRfGainCheck->isChecked() == on) {
        // Already there, but the slider may not be: this is also the path a
        // REFUSED arm takes when the operator's click had already unticked and
        // re-ticked, and the readout state has to end up matching regardless.
        applyAutoRfGainToSlider(on);
        return;
    }
    // A backend may DECLINE to arm (an RF Gain baseline above its arming
    // ceiling). The checkbox has to be able to come back down without that
    // looking like the operator unticking it, so
    // this path must not emit.
    QSignalBlocker b(m_autoRfGainCheck);
    m_autoRfGainCheck->setChecked(on);
    applyAutoRfGainToSlider(on);
}

// WNB is a radio-side noise blanker; on a backend without one the row would
// control nothing, so button and slider are hidden as a unit.
void SpectrumOverlayMenu::setRadioSideDspAvailable(bool available)
{
    if (m_wnbRow) {
        m_wnbRow->setVisible(available);
    }
}

void SpectrumOverlayMenu::setDaxStreamsAvailable(bool available)
{
    // The button lives in the menu row and the panel is a popup off it, so both
    // have to go — hiding only the button would leave the panel reachable if it
    // were already open when the capability changed.
    // Through the layout rather than a bare setVisible: updateLayout()
    // re-applies every button's
    // visibility on each expand/collapse, so a direct hide here was undone by
    // the next toggle — and a direct SHOW put the DAX button on a collapsed
    // menu with every other button hidden.
    const bool changed = m_daxStreamsAvailable != available;
    m_daxStreamsAvailable = available;
    if (changed) {
        updateLayout();
    }
    if (!available && m_daxPanel) {
        m_daxPanel->hide();
        m_daxPanelVisible = false;
    }
}

void SpectrumOverlayMenu::setTnfButtonShown(bool shown)
{
    // Build 1239 (operator, 02.01): through the layout, as the DAX button --
    // updateLayout() sets every button's visibility on each expand/collapse.
    if (m_tnfButtonShown == shown)
        return;
    m_tnfButtonShown = shown;
    updateLayout();
}

void SpectrumOverlayMenu::syncWnbState(bool on, int level, bool updating)
{
    QSignalBlocker b1(m_wnbBtn), b2(m_wnbSlider);
    Q_UNUSED(updating);
    m_wnbBtn->setChecked(on);
    m_wnbSlider->setValue(level);
    m_wnbLabel->setText(QString::number(level));
}

void SpectrumOverlayMenu::syncAnanAntennas()
{
    if (!m_ananAntRows)
        return;
    if (m_ananLnaBtn) {
        const QSignalBlocker block(m_ananLnaBtn);
        m_ananLnaBtn->setChecked(
            AppSettings::instance().value(QStringLiteral("AnanLna"), false).toBool());
    }
    const int rxAnt = std::clamp(
        AppSettings::instance().value(QStringLiteral("AnanRxAnt"), 0).toInt(), 0, 2);
    const int txAnt = std::clamp(
        AppSettings::instance().value(QStringLiteral("AnanTxAnt"), 0).toInt(), 0, 2);
    // The receive relays sit in front of ADC1 only. This pan may pick them
    // when its receiver listens to ADC1 and owns it (RX1 wins a shared ADC,
    // the same rule as the attenuator).
    const auto& ui = AetherSDR::anan::AnanUiState::instance();
    const int rx = ui.rxForPan(m_panId);
    // Build 277: the ADC the backend actually uses (one-ADC boards: ADC1).
    const bool onAdc1 = ui.rxAdc[rx == 1 ? 1 : 0] == 0;
    const bool rxEditable = onAdc1 && ui.ownsAtt(m_panId);
    const QString rxTip = !onAdc1
        ? tr("This receiver uses ADC2 (RX2 input); ANT1-3 feed ADC1")
        : rxEditable ? tr("Antenna feeding ADC1")
                     : tr("RX1 uses the same ADC and selects its antenna");
    for (int a = 0; a < 3; ++a) {
        // Operator names (Radio Setup -> Antennas, "AnanAntName1..3").
        const QString port = QStringLiteral("ANT%1").arg(a + 1);
        const QString name = AppSettings::instance()
                                 .value(QStringLiteral("AnanAntName%1").arg(a + 1), QString())
                                 .toString().trimmed();
        QString text = port;
        if (!name.isEmpty()) {
            QFont f;
            f.setPixelSize(10);
            f.setBold(true);
            // 200 px panel - 48 px label column - spacing = ~44 px a button.
            text = QFontMetrics(f).elidedText(name, Qt::ElideRight, 40);
        }
        const QString full = name.isEmpty() ? port : QStringLiteral("%1 (%2)").arg(name, port);
        if (auto* b = m_ananRxAntBtn[a]) {
            QSignalBlocker sb(b);
            b->setText(text);
            b->setChecked(a == rxAnt);
            b->setEnabled(rxEditable);
            b->setToolTip(full + QStringLiteral(" - ") + rxTip);
        }
        if (auto* b = m_ananTxAntBtn[a]) {
            QSignalBlocker sb(b);
            b->setText(text);
            b->setChecked(a == txAnt);
            b->setToolTip(full + QStringLiteral(" - Antenna used while transmitting"));
        }
    }
}

QString SpectrumOverlayMenu::attMarginToolTip()
{
    // Build 295 (as MicronSDR's ATT Auto target).
    return tr("AUTO attenuator: the noise floor is held at this level\n"
              "(dBm / 500 Hz at the ADC, on the S-meter's calibration -- the dashed\n"
              "noise line on the panadapter). It moves when the floor is more than 3 dB\n"
              "away, then goes to the target. When more attenuation no longer lowers\n"
              "the floor (the receiver's own noise), that step is taken back.\n"
              "Lower = more attenuation, more headroom against overload.");
}

// ANAN fork build 724 (operator, 25.11: "let our attenuator engine be called
// LNA and drive that LNA, automatically too; our LNA button can be hidden"):
// on a Hermes-Lite 2 the attenuator row is its LNA -- "LNA:", the gain on the
// readout (48 dB less the attenuation), more gain to the right -- and the
// Alex preamp button, which it does not have, is hidden. The engine
// underneath (manual, AUTO, per band) is the attenuator's.
void SpectrumOverlayMenu::applyHl2LnaLook()
{
    const bool hl2 = m_rfGainIsAttenuator && AetherSDR::anan::AnanUiState::instance().hermesLite;
    if (m_ananLnaBtn)
        m_ananLnaBtn->setVisible(!AetherSDR::anan::AnanUiState::instance().hermesLite);
    if (hl2 == m_rfGainIsHl2Lna || !m_rfGainSlider)
        return;
    m_rfGainIsHl2Lna = hl2;
    if (m_rfGainCaption)
        m_rfGainCaption->setText(hl2 ? QStringLiteral("LNA:")
                                     : m_rfGainIsAttenuator ? QStringLiteral("ATT:")
                                                            : QStringLiteral("RF Gain:"));
    m_rfGainSlider->setInvertedAppearance(m_rfGainIsAttenuator && !hl2);
    m_rfGainSlider->setInvertedControls(m_rfGainIsAttenuator && !hl2);
    m_rfGainSlider->setAccessibleName(hl2 ? QStringLiteral("LNA gain")
                                          : m_rfGainIsAttenuator ? QStringLiteral("Attenuator")
                                                                 : QStringLiteral("RF gain"));
    if (m_rfGainLabel)
        m_rfGainLabel->setText(rfGainReadout(m_rfGainSlider->value()));
}

void SpectrumOverlayMenu::syncAttOwnership()
{
    applyHl2LnaLook();   // build 724
    if (m_rfGainIsAttenuator)
        syncAnanAntennas();
    // Build 437: RF Delay is one transmitter setting -- every pan's field
    // shows it (one changed in another pan's menu, or by a TX profile).
    if (m_ananRfDelay && !m_ananRfDelay->hasFocus()) {
        const int v = std::clamp(AppSettings::instance().value(QStringLiteral("AnanRfDelayMs"), 25).toInt(), 1, 255);
        if (m_ananRfDelay->value() != v) {
            const QSignalBlocker b(m_ananRfDelay);
            m_ananRfDelay->setValue(v);
        }
    }
    // Build 437: the ADC row is this pan's receiver's.
    if (m_adcLabel && m_adcBtn) {
        const int rx = AetherSDR::anan::AnanUiState::instance().rxForPan(m_panId);
        const int r = (rx == 1) ? 1 : 0;
        const QString lbl = r == 0 ? QStringLiteral("RX1:") : QStringLiteral("RX2:");
        if (m_adcLabel->text() != lbl)
            m_adcLabel->setText(lbl);
        const int adc = std::clamp(AppSettings::instance()
                                       .value(r == 0 ? QStringLiteral("AnanRx1Adc") : QStringLiteral("AnanRx2Adc"), 0)
                                       .toInt(), 0, 1);
        const QString t = adc == 0 ? QStringLiteral("ADC1") : QStringLiteral("ADC2");
        if (m_adcBtn->text() != t)
            m_adcBtn->setText(t);
        m_adcBtn->setEnabled(rx == 0 || rx == 1);
        // Build 439: Dither / Random of the ADC selected now.
        if (m_ditherChk && m_randomChk) {
            auto flag = [adc](const char* what) {
                return AppSettings::instance()
                           .value(QStringLiteral("AnanAdc%1%2").arg(adc + 1).arg(QLatin1String(what)),
                                  QStringLiteral("False"))
                           .toString() == QLatin1String("True");
            };
            const QSignalBlocker b1(m_ditherChk), b2(m_randomChk);
            m_ditherChk->setChecked(flag("Dither"));
            m_randomChk->setChecked(flag("Random"));
            // Protocol 1 has one pair for the radio, ADC1's (C0=0 C3 bits 3 / 4).
            const bool p1Adc2 = AetherSDR::anan::AnanUiState::instance().protocol1 && adc == 1;
            m_ditherChk->setEnabled((rx == 0 || rx == 1) && !p1Adc2);
            m_randomChk->setEnabled((rx == 0 || rx == 1) && !p1Adc2);
        }
    }
    // Build 277: the ADC count is known once the backend has the board.
    if (m_adcRow) {
        const bool show = m_rfGainIsAttenuator
            && AetherSDR::anan::AnanUiState::instance().numAdcs >= 2;
        if (m_adcRow->isVisibleTo(m_antPanel) != show)
            m_adcRow->setVisible(show);
    }
    if (!m_rfGainIsAttenuator || !m_rfGainSlider || !m_autoRfGainCheck)
        return;
    const auto& ui = AetherSDR::anan::AnanUiState::instance();
    const int rx = ui.rxForPan(m_panId);
    const bool owner = ui.ownsAtt(m_panId);
    if (m_attTargetSlider) {
        // The margin per receiver (06.11): band noise above the receiver's
        // own, both in dBm / 500 Hz at the ADC.
        const int r = rx < 0 ? 0 : std::min(rx, 1);
        if (rx != m_attRx && !m_attTargetSlider->isSliderDown()) {
            m_attRx = rx;
            const int v = std::clamp(
                AppSettings::instance()
                    .value(AetherSDR::anan::AnanUiState::autoAttTargetKey(r),
                           AetherSDR::anan::AnanUiState::kAutoAttTargetDefaultDbm).toInt(),
                AetherSDR::anan::AnanUiState::kAutoAttTargetMinDbm,
                AetherSDR::anan::AnanUiState::kAutoAttTargetMaxDbm);
            QSignalBlocker b(m_attTargetSlider);
            m_attTargetSlider->setValue(v);
            if (m_attTargetValue)
                m_attTargetValue->setText(QStringLiteral("%1 dBm").arg(v));
        }
    }
    const bool autoOn = owner && rx >= 0 && rx < 2 && ui.autoWanted[rx];
    if (m_autoRfGainCheck->isChecked() != autoOn) {
        QSignalBlocker b(m_autoRfGainCheck);
        m_autoRfGainCheck->setChecked(autoOn);
    }
    m_autoRfGainCheck->setEnabled(owner);
    m_rfGainSlider->setEnabled(owner && !autoOn);
    if (m_attTargetSlider)
        m_attTargetSlider->setEnabled(owner);
    if (owner != m_attOwnerShown) {
        m_attOwnerShown = owner;
        if (owner) {
            applyRfGainRangeText();
        } else {
            const QString why = tr("RX1 uses the same ADC and controls its attenuator");
            m_rfGainSlider->setAccessibleDescription(why);
            m_rfGainSlider->setToolTip(why);
        }
    }
}

QString SpectrumOverlayMenu::rfGainReadout(int value) const
{
    if (m_rfGainIsHl2Lna)   // build 724: the LNA's gain, -12..+48 dB
        return QStringLiteral("%1 dB").arg(AetherSDR::anan::kHl2GainAtZeroAttDb + value);
    if (m_rfGainIsAttenuator)
        return QStringLiteral("%1 dB").arg(-value);
    return QStringLiteral("%1%2").arg(value).arg(m_rfGainUnitSuffix);
}

void SpectrumOverlayMenu::setRfGain(int gain)
{
    QSignalBlocker b(m_rfGainSlider);
    m_rfGainSlider->setValue(gain);
    m_rfGainLabel->setText(rfGainReadout(gain));
    m_lastEmittedRfGain = gain;  // keep emit-dedupe in sync with external updates
}

void SpectrumOverlayMenu::setRfGainRange(int low, int high, int step,
                                         const QString& unitSuffix)
{
    if (!m_rfGainSlider) return;
    m_rfGainUnitSuffix = unitSuffix;
    QSignalBlocker b(m_rfGainSlider);
    // ANAN-100D port: a range that tops out at 0 is an attenuator expressed as
    // negative gain. Show it as one: "ATT", 0 at the left, attenuation in dB.
    m_rfGainIsAttenuator = (high <= 0 && low < 0);
    if (m_rfGainCaption)
        m_rfGainCaption->setText(m_rfGainIsAttenuator ? QStringLiteral("ATT:")
                                                      : QStringLiteral("RF Gain:"));
    m_rfGainSlider->setInvertedAppearance(m_rfGainIsAttenuator);
    if (m_attTargetRow)
        m_attTargetRow->setVisible(m_rfGainIsAttenuator);
    // Build 277: only on a radio with two ADCs (as driven); a single-ADC
    // board has no ADC2 to choose.
    if (m_adcRow)
        m_adcRow->setVisible(m_rfGainIsAttenuator
                             && AetherSDR::anan::AnanUiState::instance().numAdcs >= 2);
    if (m_ananAntRows)
        m_ananAntRows->setVisible(m_rfGainIsAttenuator);
    if (m_rxAntLabel)
        m_rxAntLabel->setVisible(!m_rfGainIsAttenuator);
    if (m_rxAntCmb)
        m_rxAntCmb->setVisible(!m_rfGainIsAttenuator);
    m_rfGainSlider->setInvertedControls(m_rfGainIsAttenuator);
    m_rfGainSlider->setAccessibleName(m_rfGainIsAttenuator ? QStringLiteral("Attenuator")
                                                           : QStringLiteral("RF gain"));
    m_rfGainIsHl2Lna = false;
    applyHl2LnaLook();
    m_rfGainSlider->setRange(low, high);
    m_rfGainSlider->setSingleStep(step);
    m_rfGainSlider->setPageStep(step);
    m_rfGainSlider->setTickInterval(step);
    // The unit comes from the backend, so the text cannot hardcode "dB" either.
    // While Auto is armed the slider carries the read-only reason instead.
    if (m_rfGainSlider->isEnabled()) {
        applyRfGainRangeText();
    }
    // Re-render the readout in the new unit, or the number keeps the previous
    // radio's suffix until the operator next moves the slider.
    if (m_rfGainLabel) {
        m_rfGainLabel->setText(
            rfGainReadout(m_rfGainSlider->value()));
    }
}

// ── Discrete receive front-end stages ────────────────────────────────────────
//
// Cycling buttons, not sliders. These are named positions with no numeric
// relationship — "OFF / P.AMP1 / P.AMP2" is not a scale, and a slider over it
// invites the reading that P.AMP2 is twice P.AMP1. The button shows where the
// control IS and clicking advances one position, wrapping at the end.
void SpectrumOverlayMenu::setPreampLabels(const QStringList& labels)
{
    m_preampLabels = labels;
    if (m_preampStep >= labels.size())
        m_preampStep = 0;
    refreshFrontEndButtons();
}

void SpectrumOverlayMenu::setPreampStep(int step)
{
    m_preampStep = std::clamp(step, 0, std::max(0, static_cast<int>(m_preampLabels.size()) - 1));
    refreshFrontEndButtons();
}

void SpectrumOverlayMenu::setAttenuatorLabels(const QStringList& labels)
{
    m_attenuatorLabels = labels;
    if (m_attenuatorStep >= labels.size())
        m_attenuatorStep = 0;
    refreshFrontEndButtons();
}

void SpectrumOverlayMenu::setAttenuatorStep(int step)
{
    m_attenuatorStep =
        std::clamp(step, 0, std::max(0, static_cast<int>(m_attenuatorLabels.size()) - 1));
    refreshFrontEndButtons();
}

void SpectrumOverlayMenu::refreshFrontEndButtons()
{
    if (!m_preampRow || !m_attenuatorRow)
        return;

    // A one-entry list is not a control. A radio that reports only "OFF" has
    // nothing to switch between, and a button that can never change is worse
    // than no button at all.
    const auto apply = [](QWidget* row, QPushButton* btn, const QStringList& labels,
                          int step, const QString& what) {
        const bool present = labels.size() > 1;
        row->setVisible(present);
        if (!present)
            return;
        const QString position = labels.at(std::clamp(step, 0, static_cast<int>(labels.size()) - 1));
        btn->setText(position);
        // Lit when it is doing something. Position 0 is the off position by the
        // convention the backend publishes its label list in.
        QSignalBlocker b(btn);
        btn->setChecked(step > 0);
        btn->setToolTip(QStringLiteral("Receive %1 — %2.\nClick to step through: %3")
                            .arg(what, position, labels.join(" / ")));
    };

    apply(m_preampRow, m_preampBtn, m_preampLabels, m_preampStep,
          QStringLiteral("preamp"));
    apply(m_attenuatorRow, m_attenuatorBtn, m_attenuatorLabels, m_attenuatorStep,
          QStringLiteral("attenuator"));
}

// The buttons do not own their state: a click emits the request and they
// repaint from the index the backend reports.
void SpectrumOverlayMenu::setScopeModeLabels(const QStringList& labels)
{
    if (labels == m_scopeModeLabels && m_scopeModeBtns.size() == labels.size()) {
        return;
    }
    m_scopeModeLabels = labels;
    rebuildScopeModeButtons();
}

void SpectrumOverlayMenu::setScopeModeIndex(int index)
{
    m_scopeModeIndex = index;
    refreshScopeModeButtons();
}

void SpectrumOverlayMenu::setRadioFamily(const QString& family)
{
    if (family == m_radioFamily) {
        return;
    }
    m_radioFamily = family;
    refreshScopeModeButtons();
}

void SpectrumOverlayMenu::rebuildScopeModeButtons()
{
    if (!m_scopeModeRow || !m_scopeModeLayout) {
        return;
    }
    qDeleteAll(m_scopeModeBtns);
    m_scopeModeBtns.clear();
    // A radio with no choice publishes the one mode it has; show that mode
    // dimmed, not three buttons it does not offer.
    const QStringList labels = !m_scopeModeLabels.isEmpty()
        ? m_scopeModeLabels : QStringList{tr("Center"), tr("Scroll-F"), tr("Fixed")};
    for (int i = 0; i < labels.size(); ++i) {
        auto* btn = new QPushButton(labels.at(i));
        btn->setCheckable(true);
        btn->setFixedHeight(20);
        QString slug = labels.at(i).toLower();
        slug.remove(QLatin1Char('-'));
        slug.remove(QLatin1Char(' '));
        btn->setObjectName(QStringLiteral("displayScopeMode_%1").arg(slug));
        btn->setAccessibleName(tr("Scope mode %1").arg(labels.at(i)));
        m_scopeModeLayout->addWidget(btn, 1);
        m_scopeModeBtns.append(btn);
        connect(btn, &QPushButton::clicked, this, [this, i] {
            // Undo the checked state Qt gave the click; the backend's answer lights it.
            refreshScopeModeButtons();
            if (i != m_scopeModeIndex) {
                emit scopeModeChanged(i);
            }
        });
    }
    refreshScopeModeButtons();
}

void SpectrumOverlayMenu::refreshScopeModeButtons()
{
    if (!m_scopeModeRow) {
        return;
    }
    // Shown for the Icom family only (a maintainer-ruled exception to
    // dim-never-hide); within it the backend's label list decides: fewer than
    // two = an Icom whose model or firmware has no choice, dimmed with the
    // reason; two or more = the choice.
    // ANAN-100D port: only Icom offered radio-side scope modes. Hidden; see
    // docs/anan100d-port-journal.md.
    m_scopeModeRow->setVisible(false);
    const bool available = m_scopeModeLabels.size() > 1;
    const QString reason = available ? QString{}
        : tr("Scope mode selection is unavailable for this radio or firmware.");
    m_scopeModeRow->setEnabled(available);
    m_scopeModeRow->setAccessibleDescription(reason);
    for (int i = 0; i < m_scopeModeBtns.size(); ++i) {
        QSignalBlocker b(m_scopeModeBtns[i]);
        m_scopeModeBtns[i]->setChecked(available && i == m_scopeModeIndex);
        m_scopeModeBtns[i]->setAccessibleDescription(reason);
        m_scopeModeBtns[i]->setToolTip(available ? m_scopeModeRow->toolTip() : reason);
    }
}

void SpectrumOverlayMenu::setLoopState(bool loopA, bool loopB)
{
    if (!m_loopABtn || !m_loopBBtn)
        return;
    QSignalBlocker b1(m_loopABtn), b2(m_loopBBtn);
    m_loopABtn->setChecked(loopA);
    m_loopBBtn->setChecked(loopB);
}

void SpectrumOverlayMenu::setRadioCapabilities(ModelCapabilities caps)
{
    const bool bandCapabilitiesChanged =
        m_radioCapabilities.has4Meters != caps.has4Meters
        || m_radioCapabilities.has2Meters != caps.has2Meters;
    const bool loopCapabilitiesChanged =
        m_radioCapabilities.hasLoopA != caps.hasLoopA
        || m_radioCapabilities.hasLoopB != caps.hasLoopB;
    if (!bandCapabilitiesChanged && !loopCapabilitiesChanged) {
        return;  // No change — skip the rebuild.
    }
    m_radioCapabilities = caps;
    updateLoopButtonVisibility();
    if (!bandCapabilitiesChanged)
        return;
    // Delegate to setXvtrBands which already handles the full rebuild;
    // pass the cached XVTR list so we don't lose configured external
    // transverters when the model capability flags change.
    setXvtrBands(m_lastXvtrBands);
}

void SpectrumOverlayMenu::setDeclaredBands(
    const QStringList& bands, const QVector<DeclaredBandRange>& ranges)
{
    if (bands == m_declaredBands && ranges == m_declaredBandRanges)
        return;  // No change — skip the rebuild.
    m_declaredBands = bands;
    m_declaredBandRanges = ranges;
    // Same full-rebuild delegation as a capability change (above).
    setXvtrBands(m_lastXvtrBands);
}

void SpectrumOverlayMenu::updateLoopButtonVisibility()
{
    const bool showLoopA = m_radioCapabilities.hasLoopA;
    const bool showLoopB = m_radioCapabilities.hasLoopB;
    const bool canSelectLoop = isLoopSelectableRxAntenna(currentRxAntennaToken());
    if (m_loopABtn) {
        if (!showLoopA) {
            QSignalBlocker blocker(m_loopABtn);
            m_loopABtn->setChecked(false);
        }
        m_loopABtn->setVisible(showLoopA);
        m_loopABtn->setEnabled(showLoopA && canSelectLoop);
        m_loopABtn->setToolTip(canSelectLoop
            ? QStringLiteral("Toggle the LoopA receive loop/preselector path for this panadapter.")
            : QStringLiteral("LoopA requires RX ANT set to ANT1 or ANT2."));
    }
    if (m_loopBBtn) {
        if (!showLoopB) {
            QSignalBlocker blocker(m_loopBBtn);
            m_loopBBtn->setChecked(false);
        }
        m_loopBBtn->setVisible(showLoopB);
        m_loopBBtn->setEnabled(showLoopB && canSelectLoop);
        m_loopBBtn->setToolTip(canSelectLoop
            ? QStringLiteral("Toggle the LoopB receive loop/preselector path for this panadapter.")
            : QStringLiteral("LoopB requires RX ANT set to ANT1 or ANT2."));
    }
    if (m_loopRow)
        m_loopRow->setVisible(showLoopA || showLoopB);
    if (m_antPanel)
        m_antPanel->adjustSize();
}

void SpectrumOverlayMenu::setXvtrBands(const QVector<XvtrBand>& bands)
{
    m_lastXvtrBands = bands;

    const bool bandPanelWasVisible = m_bandPanel && m_bandPanel->isVisible();
    const QPoint bandPanelPos = m_bandPanel ? m_bandPanel->pos()
                                            : QPoint(x() + width(), y());

    // Remove old XVTR band buttons from main band panel
    for (auto* btn : m_xvtrBandBtns)
        btn->deleteLater();
    m_xvtrBandBtns.clear();
    // The whole band panel is destroyed and rebuilt below, so every pointer in
    // here is about to dangle. Cleared HERE rather than after the rebuild,
    // because deleteLater() on the panel takes its children with it.
    m_bandBtnFreqs.clear();
    m_bandButtons.clear();
    m_lastHighlightedBand.clear();
    m_swlToggleBtn = nullptr;   // build 950: on the panel destroyed below
    m_bandSwlOnly.clear();

    // Rebuild the main band panel to insert XVTR bands between
    // HF bands and utility buttons (WWV/GEN/2200/630/XVTR). (#571)
    if (m_bandPanel) {
        // Delete existing band panel and rebuild
        m_bandPanel->hide();
        m_bandPanel->deleteLater();
        m_bandPanel = nullptr;
    }

    m_bandPanel = new QWidget(parentWidget());
    m_bandPanel->setCursor(Qt::ArrowCursor);   // ANAN-100D port: arrow, not the pan's cursor
    applyPanelStyle(m_bandPanel, QStringLiteral("bandPanel"));
    m_bandPanel->hide();
    m_bandPanel->installEventFilter(this);

    auto* grid = new QGridLayout(m_bandPanel);
    grid->setContentsMargins(2, 2, 2, 2);
    grid->setSpacing(2);

    // HF bands (indices 0-10)
    constexpr int hfLayout[][3] = {
        {0, 1, 2},      // 160, 80, 60
        {3, 4, 5},      // 40, 30, 20
        {6, 7, 8},      // 17, 15, 12
        {9, 10, -1},    // 10, 6
    };

    auto makeBandBtn = [&](int idx) {
        auto* btn = new QPushButton(BAND_GRID[idx].label, m_bandPanel);
        btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
        AetherSDR::ButtonStyles::apply(btn, "overlay.band");
        btn->setCheckable(true);
        const QString bandName = QString::fromLatin1(BAND_GRID[idx].bandName);
        const double  freq = BAND_GRID[idx].freqMhz;
        const QString mode = QString::fromLatin1(BAND_GRID[idx].mode);
        connect(btn, &QPushButton::clicked, this, [this, bandName, freq, mode]() {
            bandButtonClicked(bandName, freq, mode);   // build 1011
        });
        m_bandBtnFreqs.append({btn, freq});
        m_bandButtons.append({btn, bandName});
        return btn;
    };

    int row = 0;
    if (!m_declaredBands.isEmpty()) {
        // The radio declared its own band set ("bands=" discovery/status
        // key — gateways presenting non-Flex hardware).  Build the grid
        // from the declaration in BandDefs order instead of the HF layout
        // + model capability flags: the radio said what it can do, so the
        // menu offers exactly that (an IC-9700 gets 2m/440/23cm, not an
        // HF grid it can't tune).
        // NB buttons are built from BandDefs here, not via makeBandBtn():
        // BAND_GRID only carries the curated HF-menu entries, so declared
        // VHF/UHF names (440, 23cm, ...) have no BAND_GRID row to reuse.
        int col = 0;
        for (const auto& def : kBands) {
            const QString bandName = QString::fromLatin1(def.name);
            if (!m_declaredBands.contains(bandName))
                continue;
            const QString label = declaredBandButtonLabel(
                bandName, m_declaredBandRanges);
            auto* btn = new QPushButton(label, m_bandPanel);
            btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
            AetherSDR::ButtonStyles::apply(btn, "overlay.band");
            btn->setCheckable(true);
            const double  freq = def.defaultFreqMhz;
            const QString mode = QString::fromLatin1(def.defaultMode);
            connect(btn, &QPushButton::clicked, this, [this, bandName, freq, mode]() {
                bandButtonClicked(bandName, freq, mode);   // build 1011
            });
            m_bandBtnFreqs.append({btn, freq});
            m_bandButtons.append({btn, bandName});
            grid->addWidget(btn, row, col % 3);
            if (++col % 3 == 0)
                ++row;
        }
        if (col % 3)
            ++row;
    } else {
        for (int r = 0; r < 4; ++r) {
            for (int col = 0; col < 3; ++col) {
                int idx = hfLayout[r][col];
                if (idx < 0) continue;
                grid->addWidget(makeBandBtn(idx), row, col);
            }
            ++row;
        }

        // Built-in transverter bands (4m / 2m) — surfaced for radios that
        // report the corresponding capability flag (FLEX-6500 Region 1: 4m;
        // FLEX-6700: 4m + 2m).  Styled identically to HF bands per #695
        // (these are native radio hardware, not user-configured XVTRs).
        if (m_radioCapabilities.has4Meters || m_radioCapabilities.has2Meters) {
            int col = 0;
            if (m_radioCapabilities.has4Meters)
                grid->addWidget(makeBandBtn(kBandIdx4m), row, col++);
            if (m_radioCapabilities.has2Meters)
                grid->addWidget(makeBandBtn(kBandIdx2m), row, col++);
            ++row;
        }
    }

    // XVTR bands (inserted between HF and utility)
    m_xvtrBandBtns.clear();
    const bool radioDeclaredBandSet = !m_declaredBands.isEmpty();
    const int xvtrBandCount = configuredXvtrBandCount(
        radioDeclaredBandSet, bands.size());
    for (int i = 0; i < xvtrBandCount; ++i) {
        auto* btn = new QPushButton(bands[i].name, m_bandPanel);
        btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
        ThemeManager::instance().applyStyleSheet(btn, xvtrNameStyle(
            AetherSDR::ButtonStyles::sheet("overlay.xvtr"), bands[i].name));
        btn->setCheckable(true);
        const double freq = bands[i].rfFreqMhz;
        const QString name = bands[i].name;
        const QString stackKey = bands[i].stackKey;
        connect(btn, &QPushButton::clicked, this, [this, name, freq, stackKey]() {
            hideAllSubPanels();
            emit bandSelected(name, freq, "USB", stackKey);
        });
        grid->addWidget(btn, row + i / 3, i % 3);
        m_xvtrBandBtns.append(btn);
        m_bandButtons.append({btn, name});
    }
    if (xvtrBandCount > 0) {
        row += (xvtrBandCount + 2) / 3;  // advance past XVTR rows
    }

    // Build 950: the broadcast bands (SWL page) before WWV / GEN; not for a
    // radio that declared its own band set.
    if (!radioDeclaredBandSet)
        row += addSwlBandButtons(grid, row);

    // Utility buttons: WWV, GEN, 2200, 630, XVTR config
    constexpr int utilLayout[][3] = {
        {11, 12, -1},   // WWV, GEN
        {13, 14, 15},   // 2200, 630, XVTR
    };
    for (int r = 0; r < 2; ++r) {
        for (int col = 0; col < 3; ++col) {
            int idx = utilLayout[r][col];
            if (idx < 0) {
                // Build 950: the SWL / HF button in WWV / GEN's empty cell.
                if (r == 0 && col == 2 && m_swlShown && !radioDeclaredBandSet)
                    grid->addWidget(makeSwlToggleButton(), row, col);
                continue;
            }
            // A declared set belongs to a backend that owns its band surface.
            // Retain only utility targets proven reachable by its reported
            // tuning range, and never expose the Flex XVTR setup entry.
            const bool xvtrSetup = idx == kBandIdxXvtr;
            const double targetMhz = BAND_GRID[idx].freqMhz;
            if (!declaredBandMenuIncludesUtility(
                    radioDeclaredBandSet, xvtrSetup, targetMhz,
                    m_tuningMinMhz, m_tuningMaxMhz)) {
                continue;
            }
            auto* btn = new QPushButton(BAND_GRID[idx].label, m_bandPanel);
            btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
            AetherSDR::ButtonStyles::apply(btn, "overlay.band");
            QString bandName = QString::fromLatin1(BAND_GRID[idx].bandName);
            double freq = BAND_GRID[idx].freqMhz;
            QString mode = QString::fromLatin1(BAND_GRID[idx].mode);
            if (xvtrSetup) {
                connect(btn, &QPushButton::clicked, this, [this]() {
                    hideAllSubPanels();
                    emit xvtrSetupRequested();
                });
            } else if (bandName.isEmpty()) {
                btn->setEnabled(false);
            } else {
                btn->setCheckable(true);
                connect(btn, &QPushButton::clicked, this, [this, bandName, freq, mode]() {
                    bandButtonClicked(bandName, freq, mode);   // build 1011
                });
                m_bandBtnFreqs.append({btn, freq});
                m_bandButtons.append({btn, bandName});
                if (bandName == QLatin1String("GEN"))
                    btn->setProperty("swlPageKeeps", true);   // build 950
            }
            grid->addWidget(btn, row, col);
        }
        ++row;
    }

    applySwlPage();   // build 950
    updateActiveBandHighlight();
    m_bandPanel->adjustSize();
    m_bandPanelVisible = bandPanelWasVisible;
    if (bandPanelWasVisible)
        showBandPanelAt(bandPanelPos);
    else
        AetherSDR::ButtonStyles::apply(m_menuBtns[kBtnBand], "overlay.menu");

    // Rebuild the XVTR sub-panel (kept as fallback)
    if (m_xvtrPanel) {
        m_xvtrPanel->deleteLater();
        m_xvtrPanel = nullptr;
    }

    m_xvtrPanel = new QWidget(parentWidget());
    m_xvtrPanel->setCursor(Qt::ArrowCursor);   // ANAN-100D port: arrow, not the pan's cursor
    applyPanelStyle(m_xvtrPanel, QStringLiteral("xvtrPanel"));
    m_xvtrPanel->hide();
    m_xvtrPanel->installEventFilter(this);
    m_xvtrPanelVisible = false;

    auto* xvGrid = new QGridLayout(m_xvtrPanel);
    xvGrid->setContentsMargins(2, 2, 2, 2);
    xvGrid->setSpacing(2);

    // btnStyle / disabledStyle: in the button-style catalogue (ButtonStyles.cpp),
    // "overlay.xvtr.panel" / "overlay.xvtr.blank" -- build 776.

    static constexpr int XVTR_COLS = 2;
    static constexpr int XVTR_MIN_ROWS = 4;
    int totalSlots = qMax(XVTR_MIN_ROWS * XVTR_COLS,
                          (bands.size() + 1 + XVTR_COLS - 1) / XVTR_COLS * XVTR_COLS);

    // Fill grid: configured bands first, then empty slots, HF button last
    int slot = 0;
    for (const auto& xvtr : bands) {
        auto* btn = new QPushButton(xvtr.name, m_xvtrPanel);
        btn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
        ThemeManager::instance().applyStyleSheet(btn, xvtrNameStyle(
            AetherSDR::ButtonStyles::sheet("overlay.xvtr.panel"), xvtr.name));

        const double freq = xvtr.rfFreqMhz;
        const QString name = xvtr.name;
        const QString stackKey = xvtr.stackKey;
        connect(btn, &QPushButton::clicked, this, [this, name, freq, stackKey]() {
            // Build 357: the same mode as the band panel's button for this
            // transverter (it was FM here and USB there).
            emit bandSelected(name, freq, "USB", stackKey);
            m_xvtrPanel->hide();
            m_xvtrPanelVisible = false;
        });

        xvGrid->addWidget(btn, slot / XVTR_COLS, slot % XVTR_COLS);
        ++slot;
    }

    // Fill remaining slots (except last) with blank disabled buttons
    while (slot < totalSlots - 1) {
        auto* blank = new QPushButton("", m_xvtrPanel);
        blank->setFixedSize(BAND_BTN_W, BAND_BTN_H);
        AetherSDR::ButtonStyles::apply(blank, "overlay.xvtr.blank");
        blank->setEnabled(false);
        xvGrid->addWidget(blank, slot / XVTR_COLS, slot % XVTR_COLS);
        ++slot;
    }

    // HF button in last slot (bottom-right)
    auto* hfBtn = new QPushButton("HF", m_xvtrPanel);
    hfBtn->setFixedSize(BAND_BTN_W, BAND_BTN_H);
    AetherSDR::ButtonStyles::apply(hfBtn, "overlay.xvtr.panel");
    connect(hfBtn, &QPushButton::clicked, this, [this]() {
        const QPoint pos = m_xvtrPanel->pos();
        if (m_xvtrPanel)
            m_xvtrPanel->hide();
        m_xvtrPanelVisible = false;
        showBandPanelAt(pos);
    });
    xvGrid->addWidget(hfBtn, slot / XVTR_COLS, slot % XVTR_COLS);

    m_xvtrPanel->adjustSize();
    if (m_wheelGuard) {
        m_wheelGuard->guardTree(
            m_bandPanel, SpectrumOverlayWheelGuard::BoundaryMode::Consume);
        m_wheelGuard->guardTree(
            m_xvtrPanel, SpectrumOverlayWheelGuard::BoundaryMode::Consume);
    }
    // The panel was rebuilt from scratch, so the range gate has to be
    // re-applied — it is a property of the radio, not of the buttons.
    applyTuningRangeToBandButtons();
}

void SpectrumOverlayMenu::setTuningRangeMhz(double minMhz, double maxMhz)
{
    if (qFuzzyCompare(m_tuningMinMhz, minMhz) && qFuzzyCompare(m_tuningMaxMhz, maxMhz))
        return;
    m_tuningMinMhz = minMhz;
    m_tuningMaxMhz = maxMhz;
    if (!m_declaredBands.isEmpty()) {
        // Utility rows are presence-gated by this range, so a new radio needs
        // a full rebuild rather than only an enabled-state refresh.
        setXvtrBands(m_lastXvtrBands);
        return;
    }
    applyTuningRangeToBandButtons();
}

void SpectrumOverlayMenu::applyTuningRangeToBandButtons()
{
    // "Not reported" is max <= min, which covers both the (0,0) disconnected
    // case and any backend that never sets a range. Everything stays enabled,
    // so this is a no-op for Flex.
    const bool constrained = m_tuningMaxMhz > m_tuningMinMhz;
    for (auto it = m_bandBtnFreqs.begin(); it != m_bandBtnFreqs.end(); ) {
        QPushButton* btn = it->first;
        if (!btn) {                       // destroyed out from under us
            it = m_bandBtnFreqs.erase(it);
            continue;
        }
        const double freq = it->second;
        const bool reachable = !constrained
                            || (freq >= m_tuningMinMhz && freq <= m_tuningMaxMhz);
        btn->setEnabled(reachable);
        btn->setToolTip(reachable
            ? QString()
            : tr("Outside this radio's tuning range (%1–%2 MHz)")
                  .arg(m_tuningMinMhz, 0, 'f', 3)
                  .arg(m_tuningMaxMhz, 0, 'f', 3));
        ++it;
    }
}

void SpectrumOverlayMenu::updateActiveBandHighlight()
{
    if (!m_slice) {
        m_lastHighlightedBand.clear();
        for (const auto& entry : m_bandButtons) {
            if (entry.button) {
                QSignalBlocker b(entry.button);
                entry.button->setChecked(false);
            }
        }
        return;
    }

    const double freq = m_slice->frequency();
    QString activeBand = activePlanBandForFrequency(m_bandPlanManager, freq);

    // Declared band ranges from connected backend/gateway.
    for (const auto& range : m_declaredBandRanges) {
        if (range.lowHz > 0.0 && range.highHz > 0.0) {
            const double lowMhz = range.lowHz / 1.0e6;
            const double highMhz = range.highHz / 1.0e6;
            if (freq >= lowMhz && freq <= highMhz) {
                activeBand = range.name;
                break;
            }
        }
    }

    // Build 950: outside the amateur bands, the broadcast band (while the SWL
    // button is shown).
    if (m_swlShown && activeBand == QLatin1String("GEN")) {
        const QString swl = BandSettings::swlBandForFrequency(freq);
        if (!swl.isEmpty())
            activeBand = swl;
    }

    // Configured XVTR bands take precedence over declared and native bands,
    // matching MainWindow::selectBand() resolution order (#5236).
    // SmartSDR transverter objects define a center RF frequency (rfFreqMhz)
    // rather than explicit band bounds in the protocol, so we match within
    // a ±500 kHz window around the configured point frequency.
    for (const auto& xvtr : m_lastXvtrBands) {
        if (std::abs(freq - xvtr.rfFreqMhz) < 0.5) {
            activeBand = xvtr.name;
            break;
        }
    }

    if (activeBand == m_lastHighlightedBand) {
        return;
    }
    m_lastHighlightedBand = activeBand;

    for (const auto& entry : m_bandButtons) {
        if (!entry.button)
            continue;

        const bool match = (entry.bandName.compare(activeBand, Qt::CaseInsensitive) == 0);
        QSignalBlocker b(entry.button);
        entry.button->setChecked(match);
    }
}

bool SpectrumOverlayMenu::closeSubPanelsOnOutsidePress(QObject* obj, QEvent* event)
{
    // Only the window-level press: Qt delivers a mouse press to the QWindow
    // first and then to the widget under it. Deciding (and consuming) there
    // keeps the click from reaching any widget, native child window included.
    auto* win = qobject_cast<QWindow*>(obj);
    if (!win)
        return false;
    QWidget* panels[] = {m_bandPanel, m_xvtrPanel, m_antPanel, m_daxPanel, m_displayPanel,
                         m_memoryPanel};
    bool anyOpen = false;
    for (QWidget* p : panels)
        anyOpen = anyOpen || (p && p->isVisible());
    if (!anyOpen || !parentWidget())
        return false;
    // Presses in other top-level windows (a combo or menu popup opened from a
    // panel, dialogs, the WB window) are theirs.
    QWindow* top = win;
    while (top->parent())
        top = top->parent();
    QWidget* hostTop = parentWidget()->window();
    if (!hostTop || top != hostTop->windowHandle())
        return false;
    const auto* me = static_cast<QMouseEvent*>(event);
    const QPoint global = me->globalPosition().toPoint();
    for (QWidget* p : panels) {
        if (p && p->isVisible() && p->rect().contains(p->mapFromGlobal(global)))
            return false;   // inside an open panel
    }
    // Build 319 (operator, 12.11): a press on this menu's own panel buttons
    // goes through to the button, whose toggle already does what is wanted --
    // another button closes the open panel and opens its own, the same button
    // closes it (toggleBandPanel & co.: hideAllSubPanels, then show if it was
    // not the open one). The arrow goes through too: toggle() collapses the
    // menu and closes everything. WB closes the open panel and opens or raises
    // the Wideband Monitor; that window has its own closing and is never
    // closed from here. +RX and any other spot keep the build 249 rule: the
    // click only closes the panel.
    auto hit = [&global](const QWidget* w) {
        return w && w->isVisible() && w->rect().contains(w->mapFromGlobal(global));
    };
    if (hit(m_toggleBtn))
        return false;
    for (int idx : {kBtnBand, kBtnAnt, kBtnDisplay, kBtnMemoryBrowse, kBtnDax}) {
        if (idx >= 0 && idx < m_menuBtns.size() && hit(m_menuBtns[idx]))
            return false;
    }
    if (kBtnWideband < m_menuBtns.size() && hit(m_menuBtns[kBtnWideband])) {
        hideAllSubPanels();
        return false;
    }
    hideAllSubPanels();
    // Build 393 (operator, 14.11): the same rule as the frequency flag's --
    // the click only closes the panel when it lands on the plot (it would
    // retune); on any control the panel closes and the control acts.
    const QWidget* under = QApplication::widgetAt(global);
    return under && under->inherits("AetherSDR::SpectrumWidget");
}

bool SpectrumOverlayMenu::eventFilter(QObject* obj, QEvent* event)
{
    if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick) {
        if (closeSubPanelsOnOutsidePress(obj, event))
            return true;
    }

    if (obj == parentWidget() && event->type() == QEvent::Resize
        && m_displayPanelVisible) {
        layoutDisplayPanel();
    }

    if (event->type() == QEvent::MouseButtonDblClick) {
        if (auto* slider = qobject_cast<QSlider*>(obj)) {
            slider->setValue(50);
            return true;
        }
    }
    // Consume panel-background mouse events so they don't reach the spectrum.
    // SpectrumOverlayWheelGuard owns wheel routing for panels and descendants.
    if (obj == m_bandPanel || obj == m_antPanel
        || obj == m_daxPanel || obj == m_displayPanel || obj == m_memoryPanel) {
        if (event->type() == QEvent::MouseButtonPress
            || event->type() == QEvent::MouseButtonRelease) {
            if (auto* panel = qobject_cast<QWidget*>(obj)) {
                if (auto* mouseEvent = dynamic_cast<QMouseEvent*>(event);
                    mouseEvent && panel->childAt(mouseEvent->pos())) {
                    return QWidget::eventFilter(obj, event);
                }
            }
            return true;  // consumed
        }
    }
    return QWidget::eventFilter(obj, event);
}

} // namespace AetherSDR
