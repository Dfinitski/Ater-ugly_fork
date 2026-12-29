#include "PhoneCwApplet.h"
#include "GuardedSlider.h"
#include "VoiceModeGate.h"   // isCwMode() — one CW-mode list, not thirteen
#include "ComboStyle.h"
#include "HGauge.h"
#include "AppletZoom.h"   // ANAN fork build 1215
#include "ButtonStyles.h"   // ANAN fork build 771
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "Theme.h"
#include "core/AppSettings.h"
#include "core/fdv/FdvState.h"   // build 1000: the RZ3QS branch

#include <algorithm>
#include <cmath>
#include <QPushButton>
#include <QAccessible>
#include <QStyle>
#include <QLabel>
#include <QLineEdit>
#include <QIntValidator>
#include <QSlider>
#include <QComboBox>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QCursor>
#include <QDebug>
#include <QJsonDocument>
#include <QMenu>
#include <QToolTip>
#include <QTimer>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QStyleOptionComboBox>
#include <QDir>
#include <QStandardPaths>
#include "core/ThemeManager.h"

namespace AetherSDR {

// The ALC Gain gauge's face, named because two places need the SAME numbers
// and one of them is "no reading" (resetAlcGain()). The HL2 ALC only reduces
// (Hl2TxAlc caps its target at unity), so readings stay at or below 0 dB;
// Hl2Backend declares TX:ALCGAIN -20..0. -20 is a presentation floor: a
// deeper reduction clamps to it.
// ANAN fork build 957 (operator, 02.12: "why does the ALC Gain scale go up to
// +30 when it always sits at 0 on transmit?" -- then "make it -20..0"): the
// face is the reading's own range, -20..0 dB; the +10..+40 half (upstream's
// face) was never reached on these radios.
static constexpr float kAlcGainGaugeMinDb = -20.0f;
static constexpr float kAlcGainGaugeMaxDb = 0.0f;

// ── Style constants ──────────────────────────────────────────────────────────

// ANAN fork build 771: kBlueActive / kGreenActive / kButtonBase (the mic and
// CW toggles) are ButtonStyles "mic.select" / "mic.toggle" -- ButtonStyles.cpp
// keeps their original text; their colours are color.button.mic.* tokens.

static const QString kStepBtnStyle =
    "QPushButton { background-color: #1a2a3a; color: #c8d8e8; "
    "border: 1px solid #205070; border-radius: 2px; font-size: 11px; "
    "font-weight: bold; padding: 0px; }";

static constexpr const char* kLabelStyle =
    "QLabel { color: #c8d8e8; font-size: 10px; }";

static constexpr const char* kDimLabelStyle =
    "QLabel { color: #8090a0; font-size: 10px; }";

static constexpr const char* kInsetEditStyle =
    "QLineEdit { font-size: 10px; background: #0a0a18; border: 1px solid #1e2e3e; "
    "border-radius: 3px; padding: 1px 2px; color: #c8d8e8; }"
    "QLineEdit:focus { border: 1px solid #00b4d8; }";

static constexpr float kAlcGaugeFloorDbfs = -20.0f;
static constexpr float kCompGaugeMaxDb = 30.0f;   // ANAN fork build 742
static constexpr float kLevelGaugeFloorDbfs = -40.0f;

// Mouse-over readout formatter for the ALC gauges — one decimal of dBFS so a
// transmitting operator can read the exact SSB-peak level off the bar rather
// than eyeballing it against the -20…0 scale. (#3936)
// Build 524 (operator, 19.11): the mic level of each microphone of an ANAN --
// 0 the computer's (PC), 1 the codec's (CDC).
static QString ananMicLevelKey(int source)
{
    return source == 1 ? QStringLiteral("AnanMicLevelCdc") : QStringLiteral("AnanMicLevelPc");
}

// Build 524: the microphone source list with its text centred -- an editable,
// read-only combo (as CatControlApplet's VFO lists); a press anywhere on it
// opens the list, which an editable combo does only on its arrow.
class CenteredMicCombo final : public GuardedComboBox {
public:
    CenteredMicCombo()
    {
        setEditable(true);
        setInsertPolicy(QComboBox::NoInsert);
        setCompleter(nullptr);
        lineEdit()->setAlignment(Qt::AlignCenter);
        lineEdit()->setReadOnly(true);
        lineEdit()->setFocusPolicy(Qt::NoFocus);
        lineEdit()->setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    void mousePressEvent(QMouseEvent* ev) override
    {
        if (ControlsLock::isLocked() || !isEnabled()) {
            ev->ignore();
            return;
        }
        if (ev->button() == Qt::LeftButton) {
            // As a press on the arrow: Qt's own way of opening the list.
            QStyleOptionComboBox opt;
            initStyleOption(&opt);
            const QPoint at = style()->subControlRect(QStyle::CC_ComboBox, &opt,
                                                      QStyle::SC_ComboBoxArrow, this).center();
            QMouseEvent onArrow(QEvent::MouseButtonPress, QPointF(at), ev->globalPosition(),
                                Qt::LeftButton, ev->buttons(), ev->modifiers());
            GuardedComboBox::mousePressEvent(&onArrow);
            ev->accept();
            return;
        }
        GuardedComboBox::mousePressEvent(ev);
    }
};

static HGauge::HoverValueFormatter alcHoverFormatter()
{
    return [](float v) {
        return QStringLiteral("%1 dBFS").arg(QString::number(v, 'f', 1));
    };
}


// ── PhoneCwApplet ────────────────────────────────────────────────────────────

PhoneCwApplet::PhoneCwApplet(QWidget* parent)
    : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("applet/digi"));
    hide();
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // Stacked widget holding Phone (index 0) and CW (index 1) panels
    m_stack = new QStackedWidget;
    buildPhonePanel();
    buildCwPanel();
    m_stack->addWidget(m_phonePanel);
    m_stack->addWidget(m_cwPanel);
    m_stack->setCurrentIndex(0);  // Phone by default

    outer->addWidget(m_stack);
}

// ── ANAN fork build 1215: scaling when popped out ──────────────────────────
//
// Operator (29.12): "let us try to make the MIC applet scalable, I want to see
// what comes out". Popped out, the scale is the applet's width over the width
// it has docked (kZoomDesignWidth), 1x .. 3x: widen the window and everything
// grows, the window's height following the content; narrow it and it shrinks
// back, never below the docked size. Docked: scale 1, exactly as before.

namespace {
constexpr int kZoomDesignWidth = 250;   // the panel's applet width
constexpr qreal kZoomMax = 3.0;
}

void PhoneCwApplet::setFloating(bool floating)
{
    if (floating == m_zoomFloating && m_zoom)
        return;
    m_zoomFloating = floating;
    if (!m_zoom) {
        if (!floating)
            return;   // never popped out: nothing to put back
        m_zoom = new AppletZoom(this);
        // HGauge paints its lettering at fixed metrics of its own.
        m_zoom->setExtraApply([this](qreal s) {
            for (HGauge* g : {m_levelGauge, m_compGauge, m_alcGainGauge,
                              m_alcGaugePhone, m_alcGaugeCw}) {
                if (g)
                    g->setMetricScale(s);
            }
        });
    }
    updateGeometry();
    scheduleZoom();
}

void PhoneCwApplet::scheduleZoom()
{
    if (m_zoomPending)
        return;
    m_zoomPending = true;
    QTimer::singleShot(0, this, [this]() {
        m_zoomPending = false;
        applyZoom();
    });
}

void PhoneCwApplet::applyZoom()
{
    if (!m_zoom)
        return;
    qreal s = 1.0;
    if (m_zoomFloating && width() > 0)
        s = std::clamp(static_cast<qreal>(width()) / kZoomDesignWidth, 1.0, kZoomMax);
    const qreal before = m_zoom->scale();
    m_zoom->setScale(s);
    if (std::abs(before - m_zoom->scale()) < 1e-6)
        return;
    qInfo().noquote() << "Mic applet: scale" << QString::number(m_zoom->scale(), 'f', 2)
                      << "at width" << width();
    // The height follows the content (setMultiMeterShown does the same).
    if (QWidget* top = window(); top && top->inherits("AetherSDR::FloatingContainerWindow")) {
        QTimer::singleShot(0, top, [top]() {
            top->resize(top->width(), top->sizeHint().height());
        });
    }
}

void PhoneCwApplet::resizeEvent(QResizeEvent* ev)
{
    QWidget::resizeEvent(ev);
    if (m_zoomFloating && ev->size().width() != ev->oldSize().width())
        scheduleZoom();
}

QSize PhoneCwApplet::minimumSizeHint() const
{
    const QSize m = QWidget::minimumSizeHint();
    if (!m_zoomFloating)
        return m;
    // Scaled up, the content's own minimum grows with it; reported as is, the
    // window could never be narrowed again. The docked minimum stands, and
    // the narrower window lowers the scale.
    return QSize(std::min(m.width(), kZoomDesignWidth), m.height());
}

// ── Phone sub-panel (existing P/CW controls) ────────────────────────────────

void PhoneCwApplet::setSelectableMicInputs(bool selectable)
{
    m_selectableMicInputs = selectable;
    // +ACC mixes the rear ACCESSORY connector in with the selected input --
    // the same Flex connector family as the MIC/BAL/LINE/ACC entries the combo
    // below collapses to PC, and the same `mic acc` wire text a radio without a
    // command plane drops. It was the one control on this row left live: it
    // toggled, lit green and stayed lit while nothing reached the radio.
    // Unavailable, dimmed, with the reason where a screen reader hears it
    // (theme-style-guide.md, Three-state controls); a tooltip alone is never
    // announced.
    if (m_accBtn) {
        m_accBtn->setEnabled(selectable);
        if (selectable) {
            m_accBtn->setToolTip(QString());
            m_accBtn->setAccessibleDescription(
                QStringLiteral("Enable accessory microphone input"));
        } else {
            const QSignalBlocker blocker(m_accBtn);
            // ANAN-100D port: in radio-mic mode it is the 20 dB boost, shown
            // from AnanMicBoost by applyRadioMicChoice(), not cleared here.
            if (!radioMicMode())
                m_accBtn->setChecked(false);
            const QString reason = QStringLiteral(
                "Unavailable: this radio has no accessory audio input. It takes "
                "transmit audio from this computer.");
            m_accBtn->setToolTip(reason);
            m_accBtn->setAccessibleDescription(reason);
        }
    }
    // ANAN-100D port: the radio-mic controls (PC/MIC/TEST, 20dB) are ours;
    // restore them whatever the early return below does.
    if (radioMicMode())
        applyRadioMicChoice();
    if (!m_micSourceCombo)
        return;
    // Rebuild rather than disable: a greyed-out MIC entry still reads as "this
    // radio has a mic input we could use", which is exactly the wrong thing to
    // tell someone whose transmission is silent because the radio is listening
    // to its network port. PC is the only source we can actually feed.
    const QString wanted = selectable ? m_micSourceCombo->currentText()
                                      : QStringLiteral("PC");
    const QStringList items = selectable
        ? QStringList{"MIC", "BAL", "LINE", "ACC", "PC"}
        : QStringList{"PC"};
    QStringList existing;
    for (int i = 0; i < m_micSourceCombo->count(); ++i)
        existing << m_micSourceCombo->itemText(i);
    if (existing == items) {
        return;   // idempotent: capabilitiesChanged fires on every edge
    }
    const bool wasUpdating = m_updatingFromModel;
    m_updatingFromModel = true;   // rebuilding must not look like an operator choice
    m_micSourceCombo->clear();
    m_micSourceCombo->addItems(items);
    const int idx = m_micSourceCombo->findText(wanted);
    m_micSourceCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    m_updatingFromModel = wasUpdating;

    // On a radio with one possible source, SAY so rather than presenting a
    // one-entry dropdown that looks broken.
    // TELL THE MODEL. Rebuilding the combo deliberately suppresses the
    // operator-intent path, which left TransmitModel still reporting "MIC"
    // while the screen showed PC — and radiocert reads the model, so it warned
    // that transmit audio capture was not running on a radio where that is
    // simply not how audio gets there.
    if (!selectable && m_model) {
        m_model->applyMicSelectionState(QStringLiteral("PC"));
    }

    m_micSourceCombo->setEnabled(selectable);
    m_micSourceCombo->setToolTip(
        selectable ? QString()
                   : QStringLiteral(
                         "This radio takes transmit audio from this computer. "
                         "Its own input selection is made on the radio."));
    applyRadioMicChoice();
}

bool PhoneCwApplet::radioMicMode() const
{
    return !m_selectableMicInputs || (m_model && m_model->hostModulation());
}

void PhoneCwApplet::applyRadioMicChoice()
{
    if (!m_micSourceCombo || !m_accBtn || !radioMicMode())
        return;
    auto& st = AppSettings::instance();
    const int micSource = st.value(QStringLiteral("AnanMicSource"), 0).toInt() == 1 ? 1 : 0;
    const bool boost = st.value(QStringLiteral("AnanMicBoost"), QStringLiteral("True")).toString()
                       == QLatin1String("True");
    {
        const QSignalBlocker blocker(m_micSourceCombo);
        // 06.11: no TEST source -- the PureSignal widget has the 2-tone.
        const QStringList items{QStringLiteral("PC"), QStringLiteral("CDC")};
        QStringList existing;
        for (int i = 0; i < m_micSourceCombo->count(); ++i)
            existing << m_micSourceCombo->itemText(i);
        if (existing != items) {
            m_micSourceCombo->clear();
            m_micSourceCombo->addItems(items);
        }
        m_micSourceCombo->setCurrentIndex(micSource);
    }
    m_micSourceCombo->setEnabled(true);
    // The Flex mic-profile list above has nothing to offer here.
    if (m_micProfileCombo)
        m_micProfileCombo->setVisible(false);
    m_micSourceCombo->setToolTip(QStringLiteral(
        "Transmit microphone:\n"
        "PC  - this computer's microphone\n"
        "MIC - the radio's own microphone jack (timed by the radio; no sound card needed)\n"
        "TEST - a two-tone (700 + 1900 Hz, full scale) through the whole voice chain\n"
        "       instead of the microphone: key MOX to check SSB drive (Thetis 2-TONE)\n"
        "The PTT button on the radio's microphone keys the transmitter either way."));
    {
        const QSignalBlocker blocker(m_accBtn);
        m_accBtn->setText(QStringLiteral("20dB"));
        m_accBtn->setFixedWidth(52);
        m_accBtn->setEnabled(true);
        m_accBtn->setChecked(boost);
    }
    // Build 522 (operator, 19.11): the boost is "Mic +20 dB" of the device
    // settings now; the button is not shown (kept for the syncs). Build 524:
    // the mic level slider ENDS where the monitor one below does -- the
    // value label is as wide as that row's (46).
    m_accBtn->setVisible(false);
    if (m_micLevelLabel)
        m_micLevelLabel->setFixedWidth(46);
    // Build 524 (operator, 19.11): each microphone has its own level. When
    // the source is another one than the slider shows the level of, that
    // microphone's stored level is put on the slider and sent to the radio
    // (after this call: it is reached from the model's own signals too).
    if (micSource != m_ananMicSrcShown && m_micLevelSlider) {
        const int was = m_ananMicSrcShown;
        m_ananMicSrcShown = micSource;
        const int now = m_micLevelSlider->value();
        // The microphone left behind keeps the level it had, if it was never
        // stored (the slider not moved since this build).
        if (was >= 0 && st.value(ananMicLevelKey(was), -1).toInt() < 0) {
            st.setValue(ananMicLevelKey(was), now);
            st.save();
        }
        const int stored = st.value(ananMicLevelKey(micSource), -1).toInt();
        // Never stored: the level stays as it is.
        if (stored >= 0 && stored != now) {
            const int v = std::clamp(stored, m_micLevelSlider->minimum(),
                                     m_micLevelSlider->maximum());
            {
                const QSignalBlocker blocker(m_micLevelSlider);
                m_micLevelSlider->setValue(v);
            }
            if (m_micLevelLabel)
                m_micLevelLabel->setText(QStringLiteral("%1%").arg(v));
            // What the slider shows by then (a profile may have set it since).
            QTimer::singleShot(0, this, [this, micSource] {
                if (m_model && !m_radeActive && radioMicMode() && m_ananMicSrcShown == micSource)
                    m_model->setMicLevel(m_micLevelSlider->value());
            });
        }
    }
    m_accBtn->setAccessibleName(QStringLiteral("Radio microphone boost"));
    const QString tip = QStringLiteral("+20 dB boost of the radio's microphone input (MIC)");
    m_accBtn->setToolTip(tip);
    m_accBtn->setAccessibleDescription(tip);
}

void PhoneCwApplet::setMicLevelMeterState(MicMeterSessionState session,
                                          bool available)
{
    const bool stateChanged = session != m_micLevelMeterSession
                              || available != m_micLevelMeterAvailable;
    m_micLevelMeterSession = session;
    m_micLevelMeterAvailable = available;
    if (!m_levelGauge) {
        return;
    }

    const bool connected = session == MicMeterSessionState::Connected;

    // A meter reading belongs to one radio session. MeterModel::clear()
    // resets its cached values on disconnect but emits no mic-meter update, so
    // explicitly discard the prior radio's fill and peak at the lifecycle
    // boundary. An unsupported connected radio gets the same reset before the
    // gauge is hidden. Reset only on a state edge: repeated capability
    // publications while disconnected must not erase live PC-mic telemetry.
    if (stateChanged && (!connected || !available)) {
        resetLevelMeter();
    }
    m_levelGauge->setVisible(!connected || available);
}

void PhoneCwApplet::setDaxVisible(bool visible)
{
    if (!m_daxBtn)
        return;
    m_daxBtn->setVisible(visible);
    if (!visible) {
        const QSignalBlocker blocker(m_daxBtn);
        m_daxBtn->setChecked(false);
    }
}

void PhoneCwApplet::buildPhonePanel()
{
    m_phonePanel = new QWidget;
    auto* vbox = new QVBoxLayout(m_phonePanel);
    vbox->setContentsMargins(4, 2, 4, 2);
    vbox->setSpacing(2);

    // ── Level gauge (mic peak, dBFS: -40 to +10) ────────────────────────
    m_levelGauge = new HGauge(kLevelGaugeFloorDbfs, 10.0f, 0.0f, "Level", "dB",
        {{-40, "-40dB"}, {-30, "-30"}, {-20, "-20"}, {-10, "-10"}, {0, "0"}, {5, "+5"}, {10, "+10"}},
        nullptr, -10.0f);
    m_levelGauge->setObjectName(QStringLiteral("phoneMicLevelGauge"));
    resetLevelMeter();
    m_levelGauge->setAccessibleName("Microphone level gauge");
    m_levelGauge->setAccessibleDescription("Microphone input level in dBFS");
    // Mouse-over readout: exact mic peak in dB. (#3936)
    m_levelGauge->setHoverValueFormatter([](float v) {
        return QStringLiteral("%1 dB").arg(QString::number(v, 'f', 1));
    });
    m_levelGauge->setHoverValuePopupEnabled(true);
    vbox->addWidget(m_levelGauge);

    // ── Compression gauge ────────────────────────────────────────────────
    // ANAN fork build 742 (operator, 25.11: "turn the scale round -- 0 at the
    // left, -30 at the right, the bar running right as the compression
    // grows; -30 for both", the multi meter's COMP too): the amount of
    // compression, 0..30 dB, labelled as the gain taken away (0 .. -30);
    // no red zone (red from above the top).
    m_compGauge = new HGauge(0.0f, kCompGaugeMaxDb, kCompGaugeMaxDb + 1.0f, "Compression", "",
        {{0, "0dB"}, {5, "-5"}, {10, "-10"}, {15, "-15"}, {20, "-20"}, {25, "-25"}, {30, "-30"}});
    m_compGauge->setAccessibleName("Compression gauge");
    m_compGauge->setAccessibleDescription("Speech compression amount in dB");
    // Mouse-over readout, as the face: the gain taken away. (#3936; build 742)
    m_compGauge->setHoverValueFormatter([](float v) {
        return QStringLiteral("%1 dB").arg(QString::number(-v, 'f', 1));
    });
    m_compGauge->setHoverValuePopupEnabled(true);
    vbox->addWidget(m_compGauge);

    // ALC Gain gauge, beside Compression: both show how much the chain changes
    // the audio, while a post-ALC level meter sits near target. Build 957:
    // the face is -20..0 dB, the reading's range (kAlcGainGaugeMaxDb); no
    // coloured zone -- the yellow and red starts lie 1 dB above the top,
    // where no reading goes (at 0 itself the "0" label would turn red).
    constexpr float kNoZoneDb = kAlcGainGaugeMaxDb + 1.0f;
    m_alcGainGauge = new HGauge(kAlcGainGaugeMinDb, kAlcGainGaugeMaxDb, kNoZoneDb,
        "ALC Gain", "dB",
        {{-20, "-20dB"}, {-15, "-15"}, {-10, "-10"}, {-5, "-5"}, {0, "0"}},
        nullptr, kNoZoneDb);
    m_alcGainGauge->setObjectName(QStringLiteral("phoneAlcGainGauge"));
    // The floor, not 0: see resetAlcGain(). A gauge built hidden must not be
    // holding a third-full bar for the moment it is revealed.
    m_alcGainGauge->setValueImmediate(kAlcGainGaugeMinDb);
    m_alcGainGauge->setAccessibleName("ALC gain gauge");
    m_alcGainGauge->setAccessibleDescription(
        "Gain the transmit ALC is applying, in dB; 0 is unity");
    m_alcGainGauge->setHoverValueFormatter([](float v) {
        // Signed, unlike Compression's face: a reduction reads negative.
        return QStringLiteral("%1%2 dB")
            .arg(v > 0.0f ? QStringLiteral("+") : QString())
            .arg(QString::number(v, 'f', 1));
    });
    m_alcGainGauge->setHoverValuePopupEnabled(true);
    // Built hidden. The Phone panel is shared with Flex, Icom and the sim,
    // none of which publish an ALCGAIN meter, and a row they cannot drive is
    // a change to their panel. setHasAlcGainMeter() is what reveals it.
    m_alcGainGauge->setVisible(m_hasAlcGainMeter);
    vbox->addWidget(m_alcGainGauge);

    // ── ALC gauge (post-SW-ALC SSB-peak, dBFS) ──────────────────────────
    // Mirrored in m_cwPanel; both gauges read from MeterModel::alcValueChanged
    // so SSB operators watching mic gain see the same indicator CW
    // operators use to verify clean keying envelope shape.
    m_alcGaugePhone = new HGauge(kAlcGaugeFloorDbfs, 0.0f, -3.0f, "ALC", "dBFS",
        {{-20, "-20"}, {-15, "-15"}, {-10, "-10"}, {-5, "-5"}, {0, "0"}});
    m_alcGaugePhone->setValueImmediate(kAlcGaugeFloorDbfs);
    m_alcGaugePhone->setAccessibleName("ALC gauge (Phone)");
    m_alcGaugePhone->setAccessibleDescription("Automatic level control — post-software-ALC peak (dBFS)");
    m_alcGaugePhone->setHoverValueFormatter(alcHoverFormatter());
    m_alcGaugePhone->setHoverValuePopupEnabled(true);
    vbox->addWidget(m_alcGaugePhone);
    vbox->addSpacing(4);

    // ── Mic profile dropdown ─────────────────────────────────────────────
    m_micProfileCombo = new GuardedComboBox;
    m_micProfileCombo->setFixedHeight(22);
    m_micProfileCombo->setAccessibleName("Microphone profile");
    m_micProfileCombo->setAccessibleDescription("Select microphone processing profile");
    AetherSDR::applyComboStyle(m_micProfileCombo);
    connect(m_micProfileCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
        if (!m_updatingFromModel && m_model) {
            QString name = m_micProfileCombo->currentText();
            if (!name.isEmpty())
                m_model->loadMicProfile(name);
        }
    });
    vbox->addWidget(m_micProfileCombo);

    // ── Mic source + level slider + +ACC ─────────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        m_micSourceCombo = new CenteredMicCombo;   // build 524: centred text
        m_micSourceCombo->setFixedWidth(55);
        m_micSourceCombo->setFixedHeight(22);
        m_micSourceCombo->setAccessibleName("Microphone source");
        m_micSourceCombo->setAccessibleDescription("Select microphone input source");
        AetherSDR::applyComboStyle(m_micSourceCombo);
        m_micSourceCombo->addItems({"MIC", "BAL", "LINE", "ACC", "PC"});
        // The full list is FlexRadio's connectors; setSelectableMicInputs()
        // narrows it to PC on a radio whose input this client cannot choose.
        connect(m_micSourceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int) {
            if (radioMicMode()) {
                // ANAN-100D port: PC / MIC is this client's choice, not the
                // radio's Flex input selection; the model keeps "PC".
                if (!m_updatingFromModel) {
                    auto& st = AppSettings::instance();
                    const QString t = m_micSourceCombo->currentText();
                    st.setValue(QStringLiteral("AnanMicSource"),
                                t == QLatin1String("CDC") ? 1 : 0);
                    st.save();
                    applyRadioMicChoice();   // build 524: that microphone's level
                }
                return;
            }
            if (!m_updatingFromModel && m_model) {
                m_model->setMicSelection(m_micSourceCombo->currentText());
            }
        });
        row->addWidget(m_micSourceCombo);

        m_micLevelSlider = new GuardedSlider(Qt::Horizontal);
        m_micLevelSlider->setRange(0, 100);
        applyPrimarySliderStyle(m_micLevelSlider);
        m_micLevelSlider->setAccessibleName("Microphone gain");
        m_micLevelSlider->setAccessibleDescription("Microphone input level, 0 to 100");
        row->addWidget(m_micLevelSlider, 1);

        m_micLevelLabel = new QLabel("50%");
        m_micLevelLabel->setStyleSheet(kLabelStyle);
        m_micLevelLabel->setFixedWidth(34);   // build 524: "100%"
        m_micLevelLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        row->addWidget(m_micLevelLabel);

        m_accBtn = new QPushButton("+ACC");
        m_accBtn->setCheckable(true);
        m_accBtn->setFixedHeight(22);
        m_accBtn->setFixedWidth(48);
        m_accBtn->setAccessibleName("Accessory mic input");
        m_accBtn->setAccessibleDescription("Enable accessory microphone input");
        AetherSDR::ButtonStyles::apply(m_accBtn, "mic.toggle");   // build 771
        row->addWidget(m_accBtn);

        connect(m_micLevelSlider, &QSlider::valueChanged, this, [this](int v) {
            m_micLevelLabel->setText(QStringLiteral("%1%").arg(v));
            // Build 524: kept for the microphone it was set with.
            if (!m_updatingFromModel && radioMicMode() && m_ananMicSrcShown >= 0) {
                auto& st = AppSettings::instance();
                st.setValue(ananMicLevelKey(m_ananMicSrcShown), v);
                st.save();
            }
            // Don't push to the radio in RADE mode: the slider is acting
            // as client-side RADE gain (PcMicGain), and sending
            // mic_level=N would silently overwrite the user's hardware-mic
            // setting. Ordinary PC mode is resolved by the capability-aware
            // model sync below; only RADE unconditionally owns client gain.
            if (!m_updatingFromModel) {
                if (m_model && !m_radeActive)
                    m_model->setMicLevel(v);
                const bool clientOwnsGain =
                    m_radeActive
                    || (m_selectableMicInputs && m_model
                        && m_model->micSelection() == QLatin1String("PC"));
                if (clientOwnsGain)
                    emit micLevelChanged(v);
            }
        });

        connect(m_accBtn, &QPushButton::toggled, this, [this](bool on) {
            if (radioMicMode()) {
                // ANAN-100D port: "+20dB" -- the radio's mic boost.
                auto& st = AppSettings::instance();
                st.setValue(QStringLiteral("AnanMicBoost"),
                            on ? QStringLiteral("True") : QStringLiteral("False"));
                st.save();
                return;
            }
            if (!m_updatingFromModel && m_model)
                m_model->setMicAcc(on);
        });

        vbox->addLayout(row);
    }

    // ── PROC + NOR/DX/DX+ slider + DAX ──────────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        // ANAN fork build 738 (operator, 25.11): the button reads COMP (only
        // its name; it is still the speech processor / PROC compressor).
        m_procBtn = new QPushButton("COMP");
        m_procBtn->setCheckable(true);
        m_procBtn->setFixedHeight(22);
        m_procBtn->setFixedWidth(56);
        m_procBtn->setAccessibleName("Speech processor");
        m_procBtn->setAccessibleDescription("Toggle speech processor for compression");
        AetherSDR::ButtonStyles::apply(m_procBtn, "mic.toggle");   // build 771
        row->addWidget(m_procBtn);

        // 3-position slider with NOR / DX / DX+ labels
        auto* procGroup = new QWidget;
        auto* procVbox = new QVBoxLayout(procGroup);
        procVbox->setContentsMargins(0, 0, 0, 0);
        procVbox->setSpacing(0);

        auto* labelsRow = new QHBoxLayout;
        labelsRow->setContentsMargins(0, 0, 0, 0);
        m_procLowLabel = new QLabel("NOR");
        m_procMidLabel = new QLabel("DX");
        m_procHighLabel = new QLabel("DX+");
        m_procLowLabel->setObjectName("procTickLow");
        m_procMidLabel->setObjectName("procTickMid");
        m_procHighLabel->setObjectName("procTickHigh");
        const QString tickLabelStyle = "QLabel { color: #c8d8e8; font-size: 8px; }";
        for (QLabel* tick : {m_procLowLabel, m_procMidLabel, m_procHighLabel}) {
            tick->setStyleSheet(tickLabelStyle);
        }
        m_procLowLabel->setAlignment(Qt::AlignLeft | Qt::AlignBottom);
        m_procMidLabel->setAlignment(Qt::AlignCenter | Qt::AlignBottom);
        m_procHighLabel->setAlignment(Qt::AlignRight | Qt::AlignBottom);
        labelsRow->addWidget(m_procLowLabel);
        labelsRow->addWidget(m_procMidLabel);
        labelsRow->addWidget(m_procHighLabel);
        procVbox->addLayout(labelsRow);

        m_procSlider = new GuardedSlider(Qt::Horizontal);
        m_procSlider->setRange(0, 2);
        m_procSlider->setTickInterval(1);
        m_procSlider->setTickPosition(QSlider::NoTicks);
        m_procSlider->setPageStep(1);
        m_procSlider->setFixedHeight(14);
        m_procSlider->setAccessibleName("Processor level");
        m_procSlider->setAccessibleDescription("Speech processor level: Normal, DX, or DX+");
        applyPrimarySliderStyle(m_procSlider);
        procVbox->addWidget(m_procSlider);

        row->addWidget(procGroup, 1);

        // The radio's own COMP number, as its front panel shows it. The
        // presets name themselves in the tick labels, so this stays hidden
        // until a continuous presentation is selected.
        m_procValueLabel = new QLabel("0");
        m_procValueLabel->setStyleSheet(kLabelStyle);
        m_procValueLabel->setFixedWidth(22);
        m_procValueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        m_procValueLabel->setAccessibleName("Compressor level value");
        m_procValueLabel->setVisible(false);
        row->addWidget(m_procValueLabel, 0, Qt::AlignBottom);

        m_daxBtn = new QPushButton("DAX");
        m_daxBtn->setCheckable(true);
        m_daxBtn->setFixedHeight(22);
        m_daxBtn->setFixedWidth(48);
        m_daxBtn->setAccessibleName("DAX digital audio");
        m_daxBtn->setAccessibleDescription("Toggle DAX digital audio exchange");
        AetherSDR::ButtonStyles::apply(m_daxBtn, "mic.select");   // build 771
        row->addWidget(m_daxBtn);

        connect(m_procBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_model)
                m_model->setSpeechProcessorEnable(on);
        });

        connect(m_procSlider, &QSlider::valueChanged, this, [this](int pos) {
            m_procValueLabel->setText(QString::number(pos));
            if (!m_updatingFromModel && m_model) {
                m_model->setSpeechProcessorLevel(pos);
            }
        });

        connect(m_daxBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_model)
                m_model->setDax(on);
        });

        vbox->addLayout(row);
    }

    // ── MON button + monitor volume slider ───────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        m_monBtn = new QPushButton("MON");
        m_monBtn->setCheckable(true);
        m_monBtn->setFixedHeight(22);
        m_monBtn->setFixedWidth(48);
        m_monBtn->setAccessibleName("TX monitor");
        m_monBtn->setAccessibleDescription("Toggle sidetone monitor of transmitted audio");
        AetherSDR::ButtonStyles::apply(m_monBtn, "mic.toggle");   // build 771
        // ANAN-100D port (operator, 31.10): MON and DUP live in the TX applet
        // now; this row is the monitor level only, "Mon lvl", aligned with
        // TX Low / TX High below. The buttons stay (hidden) for the syncs.
        m_monBtn->setParent(this);
        m_monBtn->setVisible(false);
        auto* monLbl = new QLabel(QStringLiteral("Mon lvl:"));
        monLbl->setStyleSheet(kLabelStyle);
        monLbl->setFixedWidth(48);
        row->addWidget(monLbl);

        // ANAN-100D port: DUP -- duplex. The receivers stay on the panadapter
        // and waterfall while transmitting (no TX zoom, no TX scale, no blank
        // after the over); MON is its audio counterpart.
        m_dupBtn = new QPushButton("DUP");
        m_dupBtn->setCheckable(true);
        m_dupBtn->setFixedHeight(22);
        m_dupBtn->setFixedWidth(48);
        m_dupBtn->setAccessibleName("Duplex");
        m_dupBtn->setToolTip("Duplex: the panadapter and waterfall keep showing the receiver while transmitting");
        AetherSDR::ButtonStyles::apply(m_dupBtn, "mic.toggle");   // build 771
        m_dupBtn->setChecked(AppSettings::instance().value(QStringLiteral("AnanDuplex"),
                                 QStringLiteral("False")).toString() == QLatin1String("True"));
        m_dupBtn->setVisible(false);   // moved to the TX applet
        row->addWidget(m_dupBtn);
        connect(m_dupBtn, &QPushButton::toggled, this, [](bool on) {
            auto& st = AppSettings::instance();
            st.setValue(QStringLiteral("AnanDuplex"), on ? QStringLiteral("True") : QStringLiteral("False"));
            st.save();
        });

        m_monSlider = new GuardedSlider(Qt::Horizontal);
        m_monSlider->setRange(0, 100);
        applyPrimarySliderStyle(m_monSlider);
        m_monSlider->setAccessibleName("Monitor volume");
        m_monSlider->setAccessibleDescription("TX sidetone monitor volume");
        row->addWidget(m_monSlider, 1);

        m_monLabel = new QLabel("50%");
        m_monLabel->setStyleSheet(kLabelStyle);
        m_monLabel->setFixedWidth(46);   // as TX Low / TX High
        m_monLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        row->addWidget(m_monLabel);

        connect(m_monBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_model)
                m_model->setSbMonitor(on);
        });

        connect(m_monSlider, &QSlider::valueChanged, this, [this](int v) {
            m_monLabel->setText(QStringLiteral("%1%").arg(v));
            if (!m_updatingFromModel && m_model)
                m_model->setMonGainSb(v);
        });

        vbox->addLayout(row);
    }

    // ── ANAN-100D port: TX filter low / high cut (SSB voice) ────────────
    auto txCutRow = [&](const QString& name, int lo, int hi, int step,
                        QSlider** slider, QLabel** label) {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        auto* lbl = new QLabel(name);
        lbl->setStyleSheet(kLabelStyle);
        lbl->setFixedWidth(48);
        row->addWidget(lbl);
        *slider = new GuardedSlider(Qt::Horizontal);
        (*slider)->setRange(lo, hi);
        (*slider)->setSingleStep(step);
        (*slider)->setPageStep(step);
        applyPrimarySliderStyle(*slider);
        row->addWidget(*slider, 1);
        *label = new QLabel;
        (*label)->setStyleSheet(kLabelStyle);
        (*label)->setFixedWidth(46);
        (*label)->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        row->addWidget(*label);
        vbox->addLayout(row);
    };
    txCutRow(QStringLiteral("TX Low:"), 0, 1000, 10, &m_txLowSlider, &m_txLowLabel);
    txCutRow(QStringLiteral("TX High:"), 1000, 4000, 50, &m_txHighSlider, &m_txHighLabel);
    m_txLowSlider->setToolTip(QStringLiteral("SSB transmit filter low cut, Hz"));
    m_txHighSlider->setToolTip(QStringLiteral("SSB transmit filter high cut, Hz"));
    m_txLowSlider->setValue(300);
    m_txHighSlider->setValue(2700);
    m_txLowLabel->setText(QStringLiteral("300 Hz"));
    m_txHighLabel->setText(QStringLiteral("2700 Hz"));
    connect(m_txLowSlider, &QSlider::valueChanged, this, [this](int v) {
        const int snapped = (v + 5) / 10 * 10;
        m_txLowLabel->setText(QStringLiteral("%1 Hz").arg(snapped));
        if (!m_updatingFromModel && m_model && snapped != m_model->txFilterLow())
            m_model->setTxFilterLow(std::min(snapped, m_model->txFilterHigh()
                                                      - m_model->txFilterMinWidthHz()));
    });
    connect(m_txHighSlider, &QSlider::valueChanged, this, [this](int v) {
        const int snapped = (v + 25) / 50 * 50;
        m_txHighLabel->setText(QStringLiteral("%1 Hz").arg(snapped));
        if (!m_updatingFromModel && m_model && snapped != m_model->txFilterHigh())
            m_model->setTxFilterHigh(std::max(snapped, m_model->txFilterLow()
                                                       + m_model->txFilterMinWidthHz()));
    });

    // ANAN fork build 1074 (operator, 15.12): VOX -- the button, the trigger
    // level (on the Level gauge's dBFS scale), the hang time after the voice
    // stops, and anti-VOX (the microphone must beat the receive audio by the
    // set margin, so the loudspeaker does not key the transmitter). Shown by
    // View > Appearance > "Show VOX Settings". The values are kept; VOX
    // itself starts off.
    {
        m_voxBox = new QWidget;
        auto* vb = new QVBoxLayout(m_voxBox);
        vb->setContentsMargins(0, 0, 0, 0);
        vb->setSpacing(2);
        auto& st = AppSettings::instance();
        auto makeRow = [&](QPushButton* btn, const QString& name, int lo, int hi, int step, int value,
                           QSlider** slider, QLabel** label) {
            auto* row = new QHBoxLayout;
            row->setSpacing(4);
            if (btn) {
                btn->setFixedHeight(22);
                btn->setFixedWidth(48);
                row->addWidget(btn);
            } else {
                auto* lbl = new QLabel(name);
                lbl->setStyleSheet(kLabelStyle);
                lbl->setFixedWidth(48);
                row->addWidget(lbl);
            }
            *slider = new GuardedSlider(Qt::Horizontal);
            (*slider)->setRange(lo, hi);
            (*slider)->setSingleStep(step);
            (*slider)->setPageStep(step);
            (*slider)->setValue(value);
            applyPrimarySliderStyle(*slider);
            row->addWidget(*slider, 1);
            *label = new QLabel;
            (*label)->setStyleSheet(kLabelStyle);
            (*label)->setFixedWidth(46);
            (*label)->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            row->addWidget(*label);
            vb->addLayout(row);
        };
        m_voxBtn = new QPushButton(QStringLiteral("VOX"));
        m_voxBtn->setCheckable(true);
        m_voxBtn->setObjectName(QStringLiteral("micVoxButton"));
        m_voxBtn->setAccessibleName(QStringLiteral("VOX voice-operated transmit"));
        m_voxBtn->setToolTip(QStringLiteral(
            "VOX: the voice keys the transmitter (as MOX) in LSB, USB, DSB, AM, SAM and FM.\n"
            "The slider is the trigger level on the Level gauge above."));
        AetherSDR::ButtonStyles::apply(m_voxBtn, "mic.toggle");
        makeRow(m_voxBtn, QString(), -70, 0, 1,
                std::clamp(st.value(QStringLiteral("AnanVoxThresholdDb"), -30).toInt(), -70, 0),
                &m_voxLevelSlider, &m_voxLevelLabel);
        m_voxLevelSlider->setAccessibleName(QStringLiteral("VOX trigger level"));
        makeRow(nullptr, QStringLiteral("Delay:"), 50, 2000, 50,
                std::clamp(st.value(QStringLiteral("AnanVoxHangMs"), 300).toInt(), 50, 2000),
                &m_voxHangSlider, &m_voxHangLabel);
        m_voxHangSlider->setToolTip(QStringLiteral("How long the transmitter stays on after the voice stops"));
        m_voxHangSlider->setAccessibleName(QStringLiteral("VOX delay"));
        m_antiVoxBtn = new QPushButton(QStringLiteral("Anti"));
        m_antiVoxBtn->setCheckable(true);
        m_antiVoxBtn->setObjectName(QStringLiteral("micAntiVoxButton"));
        m_antiVoxBtn->setAccessibleName(QStringLiteral("Anti-VOX"));
        m_antiVoxBtn->setToolTip(QStringLiteral(
            "Anti-VOX: the receiver's own audio from the loudspeaker does not key the\n"
            "transmitter -- the microphone must be louder than the receive audio by the\n"
            "margin on the slider."));
        AetherSDR::ButtonStyles::apply(m_antiVoxBtn, "mic.toggle");
        m_antiVoxBtn->setChecked(st.value(QStringLiteral("AnanAntiVoxEnabled"), QStringLiteral("False"))
                                     .toString() == QLatin1String("True"));
        makeRow(m_antiVoxBtn, QString(), 0, 40, 1,
                std::clamp(st.value(QStringLiteral("AnanAntiVoxDb"), 10).toInt(), 0, 40),
                &m_antiVoxSlider, &m_antiVoxLabel);
        m_antiVoxSlider->setAccessibleName(QStringLiteral("Anti-VOX margin"));

        const auto showLevel = [this](int v) { m_voxLevelLabel->setText(QStringLiteral("%1 dB").arg(v)); };
        const auto showHang = [this](int v) { m_voxHangLabel->setText(QStringLiteral("%1 ms").arg(v)); };
        const auto showAnti = [this](int v) { m_antiVoxLabel->setText(QStringLiteral("%1 dB").arg(v)); };
        showLevel(m_voxLevelSlider->value());
        showHang(m_voxHangSlider->value());
        showAnti(m_antiVoxSlider->value());
        connect(m_voxLevelSlider, &QSlider::valueChanged, this, [showLevel](int v) {
            showLevel(v);
            AppSettings::instance().setValue(QStringLiteral("AnanVoxThresholdDb"), v);
        });
        connect(m_voxHangSlider, &QSlider::valueChanged, this, [this, showHang](int v) {
            const int snapped = std::clamp((v + 25) / 50 * 50, 50, 2000);
            if (snapped != v) {
                m_voxHangSlider->setValue(snapped);
                return;
            }
            showHang(v);
            AppSettings::instance().setValue(QStringLiteral("AnanVoxHangMs"), v);
        });
        connect(m_antiVoxSlider, &QSlider::valueChanged, this, [showAnti](int v) {
            showAnti(v);
            AppSettings::instance().setValue(QStringLiteral("AnanAntiVoxDb"), v);
        });
        connect(m_antiVoxBtn, &QPushButton::toggled, this, [](bool on) {
            auto& s = AppSettings::instance();
            s.setValue(QStringLiteral("AnanAntiVoxEnabled"), on ? QStringLiteral("True") : QStringLiteral("False"));
            s.save();
        });
        connect(m_voxBtn, &QPushButton::toggled, this, [this](bool on) {
            AppSettings::instance().save();   // the sliders' values with it
            emit voxToggled(on);
        });
        m_voxBox->setVisible(st.value(QStringLiteral("ShowVoxSettings"), QStringLiteral("False"))
                                 .toString() == QLatin1String("True"));
        vbox->addWidget(m_voxBox);
    }

    // Build 405: microphone profiles (see PhoneCwApplet.h).
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        for (int i = 0; i < 4; ++i) {
            auto* b = new QPushButton(QStringLiteral("Profile %1").arg(i + 1));
            b->setObjectName(QStringLiteral("micProfileButton%1").arg(i + 1));
            b->setCheckable(true);
            b->setFixedHeight(22);
            b->setFocusPolicy(Qt::NoFocus);
            AetherSDR::ButtonStyles::apply(b, "mic.select");   // build 771
            b->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(b, &QPushButton::clicked, this, [this, i] { recallMicProfile(i, true); });
            connect(b, &QPushButton::customContextMenuRequested, this, [this, i, b](const QPoint& pos) {
                if (m_profileGroup.isEmpty())
                    return;
                QMenu menu(this);
                QAction* save = menu.addAction(
                    QStringLiteral("Save current to Profile %1 (%2)").arg(i + 1).arg(m_profileGroup));
                if (menu.exec(b->mapToGlobal(pos)) == save)
                    saveMicProfile(i);
            });
            m_profileBtn[i] = b;
            row->addWidget(b, 1);
        }
        vbox->addLayout(row);
        refreshProfileButtons();
    }
}

// ── Build 405: microphone profiles ───────────────────────────────────────────

QString PhoneCwApplet::profileKey(int slot) const
{
    return QStringLiteral("MicProfile_%1_%2").arg(m_profileGroup).arg(slot + 1);
}

namespace {
// Build 1000: build 999's profiles (toggle, own settings kept apart, the
// transmitter only) are the RZ3QS branch's -- the FreeDV text field reading
// RZ3QS, as the AeRX / AeTX buttons (builds 606 / 612).
bool micProfilesRz3qs()
{
    return fdv::FdvState::instance().callsign == QLatin1String("RZ3QS");
}
} // namespace

QString PhoneCwApplet::profileLastKey() const
{
    return QStringLiteral("MicProfileLast_%1").arg(m_profileGroup);
}

// Build 999: the own settings of the group, kept while a profile is lit.
QString PhoneCwApplet::profileBaseKey() const
{
    return QStringLiteral("MicProfileBase_%1").arg(m_profileGroup);
}

bool PhoneCwApplet::profileSaved(int slot) const
{
    if (m_profileGroup.isEmpty() || slot < 0 || slot > 3)
        return false;
    return !AppSettings::instance().value(profileKey(slot), "").toString().isEmpty();
}

int PhoneCwApplet::litProfile() const
{
    if (m_profileGroup.isEmpty())
        return 0;
    const int last = AppSettings::instance().value(profileLastKey(), 0).toInt();
    return (last >= 1 && last <= 4 && profileSaved(last - 1)) ? last : 0;
}

QJsonObject PhoneCwApplet::captureMicProfile() const
{
    QJsonObject p;
    p[QStringLiteral("version")] = 1;
    p[QStringLiteral("micSource")] = m_micSourceCombo->currentText();
    p[QStringLiteral("micLevel")] = m_micLevelSlider->value();
    // Build 524: and the level of each microphone of an ANAN.
    if (radioMicMode()) {
        auto& st = AppSettings::instance();
        const int shown = m_ananMicSrcShown == 1 ? 1 : 0;
        const int now = m_micLevelSlider->value();
        p[QStringLiteral("micLevelPc")] =
            shown == 0 ? now : st.value(ananMicLevelKey(0), now).toInt();
        p[QStringLiteral("micLevelCdc")] =
            shown == 1 ? now : st.value(ananMicLevelKey(1), now).toInt();
    }
    // Build 523 (operator, 19.11): the radio's +20 dB mic boost is a device
    // setting ("Mic +20 dB") and is not part of a profile any more; only the
    // +ACC input of a radio with selectable inputs is.
    if (!radioMicMode())
        p[QStringLiteral("boost")] = m_accBtn->isChecked();
    p[QStringLiteral("proc")] = m_procBtn->isChecked();
    p[QStringLiteral("procLevel")] = m_procSlider->value();
    // Build 422: not in FDV -- the sliders show the sub-mode's band there.
    if (m_profileGroup != QLatin1String("FDV")) {
        p[QStringLiteral("txLow")] = m_txLowSlider->value();
        p[QStringLiteral("txHigh")] = m_txHighSlider->value();
    }
    if (captureAetherTx)
        p[QStringLiteral("aetherTx")] = captureAetherTx();
    if (captureEq)
        p[QStringLiteral("eq")] = captureEq();   // build 414
    return p;
}

// Through the applet's own controls: each one already knows how to reach the
// radio, the settings and the model, so a profile cannot drift from what the
// controls do by hand.
void PhoneCwApplet::applyMicProfile(const QJsonObject& p)
{
    if (p.contains(QStringLiteral("micSource"))) {
        const int idx = m_micSourceCombo->findText(p.value(QStringLiteral("micSource")).toString());
        if (idx >= 0 && idx != m_micSourceCombo->currentIndex())
            m_micSourceCombo->setCurrentIndex(idx);
    }
    // Build 524: a profile with a level per microphone -- both are stored,
    // the one of the microphone in use goes to the slider. An older profile
    // has one level, taken for the microphone in use.
    if (radioMicMode() && p.contains(QStringLiteral("micLevelPc"))
        && p.contains(QStringLiteral("micLevelCdc"))) {
        auto& st = AppSettings::instance();
        const int pc = p.value(QStringLiteral("micLevelPc")).toInt(m_micLevelSlider->value());
        const int cdc = p.value(QStringLiteral("micLevelCdc")).toInt(m_micLevelSlider->value());
        st.setValue(ananMicLevelKey(0), pc);
        st.setValue(ananMicLevelKey(1), cdc);
        st.save();
        const int src = st.value(QStringLiteral("AnanMicSource"), 0).toInt() == 1 ? 1 : 0;
        m_ananMicSrcShown = src;
        m_micLevelSlider->setValue(src == 1 ? cdc : pc);
    } else if (p.contains(QStringLiteral("micLevel")))
        m_micLevelSlider->setValue(p.value(QStringLiteral("micLevel")).toInt(m_micLevelSlider->value()));
    // Build 523: a "boost" stored by an older build is left alone in
    // radio-mic mode (see captureMicProfile).
    if (p.contains(QStringLiteral("boost")) && !radioMicMode())
        m_accBtn->setChecked(p.value(QStringLiteral("boost")).toBool());
    if (p.contains(QStringLiteral("proc")))
        m_procBtn->setChecked(p.value(QStringLiteral("proc")).toBool());
    if (p.contains(QStringLiteral("procLevel")))
        m_procSlider->setValue(p.value(QStringLiteral("procLevel")).toInt(m_procSlider->value()));
    // High, low, high: each cut is clamped against the other by the model.
    // Build 422: an FDV profile saved before 422 holds the sub-mode's band
    // here; it must not become the SSB filter.
    if (m_profileGroup != QLatin1String("FDV") && p.contains(QStringLiteral("txHigh"))) {
        const int hi = p.value(QStringLiteral("txHigh")).toInt(m_txHighSlider->value());
        const int lo = p.value(QStringLiteral("txLow")).toInt(m_txLowSlider->value());
        m_txHighSlider->setValue(hi);
        m_txLowSlider->setValue(lo);
        m_txHighSlider->setValue(hi);
    }
    if (applyAetherTx && p.value(QStringLiteral("aetherTx")).isObject())
        applyAetherTx(p.value(QStringLiteral("aetherTx")).toObject());
    // After AetherTX: the 8-band EQ shares slots 0..7 of the transmit ClientEq
    // with it, and the two were saved together. A profile saved before 414
    // has no "eq": the equalizers stay as they are.
    if (applyEq && p.value(QStringLiteral("eq")).isObject())
        applyEq(p.value(QStringLiteral("eq")).toObject());
}

void PhoneCwApplet::saveMicProfile(int slot)
{
    if (m_profileGroup.isEmpty() || slot < 0 || slot > 3)
        return;
    auto& st = AppSettings::instance();
    const QString text =
        QString::fromUtf8(QJsonDocument(captureMicProfile()).toJson(QJsonDocument::Compact));
    // Build 999: saving lights the slot; with none lit before, the settings
    // saved are also the own ones a second click gives back.
    if (micProfilesRz3qs() && litProfile() == 0)
        st.setValue(profileBaseKey(), text);
    st.setValue(profileKey(slot), text);
    st.setValue(profileLastKey(), slot + 1);
    st.save();
    qInfo().noquote() << "Mic profile saved:" << m_profileGroup << slot + 1;
    refreshProfileButtons();
}

void PhoneCwApplet::recallMicProfile(int slot, bool byOperator)
{
    if (m_profileGroup.isEmpty() || slot < 0 || slot > 3) {
        refreshProfileButtons();
        return;
    }
    auto& st = AppSettings::instance();
    // Build 999: the lit profile clicked again -- the own settings back, none
    // lit (as the AeR / AeT presets of the bottom bar).
    if (byOperator && micProfilesRz3qs() && litProfile() == slot + 1) {
        const QJsonObject base =
            QJsonDocument::fromJson(st.value(profileBaseKey(), "").toString().toUtf8()).object();
        if (!base.isEmpty())
            applyMicProfile(base);
        st.setValue(profileLastKey(), 0);
        st.remove(profileBaseKey());
        st.save();
        qInfo().noquote() << "Mic profile off:" << m_profileGroup << slot + 1
                          << (base.isEmpty() ? "(no own settings kept)" : "(own settings back)");
        refreshProfileButtons();
        return;
    }
    const QJsonObject p = QJsonDocument::fromJson(st.value(profileKey(slot), "").toString().toUtf8()).object();
    if (p.isEmpty()) {
        if (byOperator)
            QToolTip::showText(QCursor::pos(),
                               QStringLiteral("Profile %1 (%2) is empty -- right click: Save current")
                                   .arg(slot + 1).arg(m_profileGroup), m_profileBtn[slot]);
        refreshProfileButtons();
        return;
    }
    // Build 999: switched on from none -- the own settings kept apart.
    if (byOperator && micProfilesRz3qs() && litProfile() == 0)
        st.setValue(profileBaseKey(),
                    QString::fromUtf8(QJsonDocument(captureMicProfile()).toJson(QJsonDocument::Compact)));
    applyMicProfile(p);
    st.setValue(profileLastKey(), slot + 1);
    if (byOperator)
        st.save();
    qInfo().noquote() << "Mic profile applied:" << m_profileGroup << slot + 1
                      << (byOperator ? "(button)" : "(mode change)");
    refreshProfileButtons();
}

void PhoneCwApplet::refreshProfileButtons()
{
    auto& st = AppSettings::instance();
    const bool on = !m_profileGroup.isEmpty();
    const int last = on ? st.value(QStringLiteral("MicProfileLast_%1").arg(m_profileGroup), 0).toInt() : 0;
    for (int i = 0; i < 4; ++i) {
        QPushButton* b = m_profileBtn[i];
        if (!b)
            continue;
        const bool saved = on && !st.value(profileKey(i), "").toString().isEmpty();
        b->setEnabled(on);
        const QSignalBlocker block(b);
        b->setChecked(on && saved && last == i + 1);
        if (micProfilesRz3qs()) {   // build 999 / 1000
            b->setToolTip(!on ? QStringLiteral("Transmit profiles (= AeT1..AeT4): SSB, AM, FM and FDV on the transmitting receiver")
                              : saved ? QStringLiteral("%1, profile %2 (= AeT%2): click to apply, click again: "
                                                       "back to the own settings; right click: Save current")
                                            .arg(m_profileGroup).arg(i + 1)
                                      : QStringLiteral("%1, profile %2 (= AeT%2): empty -- right click: Save current")
                                            .arg(m_profileGroup).arg(i + 1));
        } else {
            b->setToolTip(!on ? QStringLiteral("Microphone profiles: SSB, AM, FM and FDV on the transmitting receiver")
                              : saved ? QStringLiteral("%1, profile %2: click to apply; right click: Save current")
                                            .arg(m_profileGroup).arg(i + 1)
                                      : QStringLiteral("%1, profile %2: empty -- right click: Save current")
                                            .arg(m_profileGroup).arg(i + 1));
        }
    }
    if (profilesChanged)
        profilesChanged();   // build 999: AeT1..AeT4
}

void PhoneCwApplet::setMicProfileGroup(const QString& group)
{
    // Build 422 (operator, 15.11): in FreeDV the transmit filter is the
    // sub-mode's band (Hl2Backend::effectiveTxPassband) and nothing filters
    // the microphone -- the sliders did nothing and a move was stored as the
    // SSB filter. Locked while FDV is on the transmitting receiver, showing
    // the band the model echoes.
    const bool fdv = group == QLatin1String("FDV");
    if (m_txLowSlider && m_txHighSlider && m_txFilterFdvLocked != fdv) {
        m_txFilterFdvLocked = fdv;
        const QString tip = fdv ? QStringLiteral("FreeDV: the transmit filter is the sub-mode's band; "
                                                 "the SSB filter comes back on leaving FreeDV")
                                : QString();
        m_txLowSlider->setEnabled(!fdv);
        m_txHighSlider->setEnabled(!fdv);
        m_txLowSlider->setToolTip(fdv ? tip : QStringLiteral("SSB transmit filter low cut, Hz"));
        m_txHighSlider->setToolTip(fdv ? tip : QStringLiteral("SSB transmit filter high cut, Hz"));
    }
    if (group == m_profileGroup && m_profileGroupSeen)
        return;
    const bool first = !m_profileGroupSeen;
    m_profileGroupSeen = true;
    m_profileGroup = group;
    refreshProfileButtons();
    // The first group after start is the state the program was closed in:
    // the controls already hold it. After that, entering a group applies the
    // profile used last there.
    if (first || group.isEmpty())
        return;
    const int last = AppSettings::instance().value(QStringLiteral("MicProfileLast_%1").arg(group), 0).toInt();
    if (last >= 1 && last <= 4)
        recallMicProfile(last - 1, false);
}

void PhoneCwApplet::syncTxFilterFromModel()
{
    if (!m_model || !m_txLowSlider || !m_txHighSlider)
        return;
    const QSignalBlocker b1(m_txLowSlider);
    const QSignalBlocker b2(m_txHighSlider);
    m_txLowSlider->setValue(m_model->txFilterLow());
    m_txHighSlider->setValue(m_model->txFilterHigh());
    m_txLowLabel->setText(QStringLiteral("%1 Hz").arg(m_model->txFilterLow()));
    m_txHighLabel->setText(QStringLiteral("%1 Hz").arg(m_model->txFilterHigh()));
}

void PhoneCwApplet::setSpeechProcessorPresentation(const QString& label, int maximum)
{
    maximum = qBound(2, maximum, 100);
    const bool continuousCompressor = maximum > 2;
    const QString accessibleName = continuousCompressor
        ? tr("Speech compressor") : tr("Speech processor");
    // ANAN fork build 738: always "COMP" (operator: rename PROC, the name only).
    Q_UNUSED(label);
    m_procBtn->setText(QStringLiteral("COMP"));
    // The four bold glyphs are ambiguous at the legacy button's 48 px width
    // on macOS (the final P renders like F). Give only the continuous IC-9700
    // presentation enough room and a clearer weight; preserve every legacy
    // backend's established PROC geometry and typography exactly.
    m_procBtn->setFixedWidth(56);   // ANAN-100D port: "PROC" was clipped at 48
    m_procBtn->setProperty("continuousCompressor", continuousCompressor);
    m_procBtn->style()->unpolish(m_procBtn);
    m_procBtn->style()->polish(m_procBtn);
    if (m_procBtn->accessibleName() != accessibleName) {
        m_procBtn->setAccessibleName(accessibleName);
        if (QAccessible::isActive()) {
            QAccessibleEvent event(m_procBtn, QAccessible::NameChanged);
            QAccessible::updateAccessibility(&event);
        }
    }
    const QString buttonDescription = continuousCompressor
        ? tr("Toggle the radio speech compressor")
        : tr("Toggle speech processor for compression");
    if (m_procBtn->accessibleDescription() != buttonDescription) {
        m_procBtn->setAccessibleDescription(buttonDescription);
        if (QAccessible::isActive()) {
            QAccessibleEvent event(m_procBtn, QAccessible::DescriptionChanged);
            QAccessible::updateAccessibility(&event);
        }
    }
    const QSignalBlocker blocker(m_procSlider);
    // A tenth of the range per page: one COMP step on the MK2's 0..10, ten
    // percent on the IC-9700's 0..100, one preset on NOR/DX/DX+.
    const int pageStep = std::max(1, maximum / 10);
    m_procSlider->setRange(0, maximum);
    m_procSlider->setPageStep(pageStep);
    m_procSlider->setTickInterval(pageStep);
    m_procLowLabel->setText(maximum == 2 ? QStringLiteral("NOR") : QStringLiteral("0"));
    m_procMidLabel->setText(maximum == 2 ? QStringLiteral("DX")
                                         : QString::number(maximum / 2));
    m_procHighLabel->setText(maximum == 2 ? QStringLiteral("DX+")
                                          : QString::number(maximum));
    const QString sliderDescription = maximum == 2
        ? tr("Speech processor level: Normal, DX, or DX+")
        : (maximum == 100 ? tr("Speech compressor level from 0 to 100 percent")
                          : tr("Speech compressor level from 0 to %1").arg(maximum));
    if (m_procSlider->accessibleDescription() != sliderDescription) {
        m_procSlider->setAccessibleDescription(sliderDescription);
        if (QAccessible::isActive()) {
            QAccessibleEvent event(m_procSlider, QAccessible::DescriptionChanged);
            QAccessible::updateAccessibility(&event);
        }
    }
    if (m_model) {
        m_procSlider->setValue(m_model->speechProcessorLevel());
    }
    // The blocker above swallowed valueChanged, so the readout follows here.
    m_procValueLabel->setText(QString::number(m_procSlider->value()));
    m_procValueLabel->setVisible(continuousCompressor);
}

// ── CW sub-panel ─────────────────────────────────────────────────────────────

void PhoneCwApplet::setCwControlLimits(int minWpm, int maxWpm, int minPitchHz,
                                      int maxPitchHz, int pitchStepHz)
{
    if (minWpm > maxWpm || minPitchHz > maxPitchHz || pitchStepHz < 1) {
        return;
    }
    // Changing sessions must not turn a range clamp into a radio command.
    const QSignalBlocker blocker(m_speedSlider);
    m_speedSlider->setRange(minWpm, maxWpm);
    auto* speedValidator = qobject_cast<QIntValidator*>(
        const_cast<QValidator*>(m_speedEdit->validator()));
    speedValidator->setRange(minWpm, maxWpm);
    if (!m_speedEdit->hasFocus() || !m_speedEdit->hasAcceptableInput()) {
        m_speedEdit->setText(QString::number(m_speedSlider->value()));
    }
    m_speedEdit->setAccessibleDescription(
        tr("CW keying speed in words per minute, %1 to %2").arg(minWpm).arg(maxWpm));
    m_pitchMinHz = minPitchHz;
    m_pitchMaxHz = maxPitchHz;
    m_pitchStepHz = pitchStepHz;
    const QSignalBlocker pitchBlocker(m_pitchSlider);
    m_pitchSlider->setRange(minPitchHz, maxPitchHz);
    if (m_model) {
        m_pitchSlider->setValue(m_model->cwPitch());
    }
    m_pitchSlider->setSingleStep(pitchStepHz);
    m_pitchSlider->setPageStep(pitchStepHz * 10);
    auto* pitchValidator = qobject_cast<QIntValidator*>(
        const_cast<QValidator*>(m_pitchEdit->validator()));
    pitchValidator->setRange(minPitchHz, maxPitchHz);
    if (!m_pitchEdit->hasFocus() || !m_pitchEdit->hasAcceptableInput()) {
        m_pitchEdit->setText(QString::number(
            m_model ? m_model->cwPitch() : m_pitchSlider->value()));
    }
    m_pitchEdit->setAccessibleDescription(
        tr("CW sidetone pitch in Hz, %1 to %2").arg(minPitchHz).arg(maxPitchHz));
    m_pitchSlider->setAccessibleDescription(m_pitchEdit->accessibleDescription());
}

void PhoneCwApplet::commitCwPitch(int value)
{
    if (m_updatingFromModel) {
        return;
    }
    const int bounded = qBound(m_pitchMinHz, value, m_pitchMaxHz);
    const int hz = qBound(m_pitchMinHz,
        m_pitchMinHz + qRound(static_cast<double>(bounded - m_pitchMinHz)
                             / m_pitchStepHz) * m_pitchStepHz,
        m_pitchMaxHz);
    const QSignalBlocker blocker(m_pitchSlider);
    if (m_model) {
        m_model->setCwPitch(hz);
    }
    const int displayedHz = m_model && m_model->confirmsReceiveCwPitch()
        ? m_model->cwPitch() : hz;
    m_pitchSlider->setValue(displayedHz);
    m_pitchEdit->setText(QString::number(displayedHz));
}

void PhoneCwApplet::buildCwPanel()
{
    m_cwPanel = new QWidget;
    auto* vbox = new QVBoxLayout(m_cwPanel);
    vbox->setContentsMargins(4, 2, 4, 6);
    vbox->setSpacing(4);

    // ── ALC gauge (post-SW-ALC SSB-peak, dBFS) ──────────────────────────
    // Mirrors the Phone-panel ALC gauge — both read from the same
    // MeterModel::alcValueChanged source.  Range covers normal operating
    // window by default (-20…0 dBFS); capabilities select native percent.
    m_alcGaugeCw = new HGauge(kAlcGaugeFloorDbfs, 0.0f, -3.0f, "ALC", "dBFS",
        {{-20, "-20"}, {-15, "-15"}, {-10, "-10"}, {-5, "-5"}, {0, "0"}});
    m_alcGaugeCw->setValueImmediate(kAlcGaugeFloorDbfs);
    m_alcGaugeCw->setAccessibleName("ALC gauge (CW)");
    m_alcGaugeCw->setAccessibleDescription("Automatic level control — post-software-ALC peak (dBFS)");
    m_alcGaugeCw->setHoverValueFormatter(alcHoverFormatter());
    m_alcGaugeCw->setHoverValuePopupEnabled(true);
    vbox->addWidget(m_alcGaugeCw);
    vbox->addSpacing(2);

    // All left-side labels/buttons share the same width so sliders align.
    static constexpr int kLeftColW = 70;
    static constexpr int kValueW   = 36;
    static constexpr int kGap      = 4;   // pad between label/button and slider

    // ── Delay: label + slider + inset value ─────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        auto* lbl = new QLabel("Delay:");
        AetherSDR::ThemeManager::instance().applyStyleSheet(lbl, "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
        lbl->setFixedWidth(kLeftColW);
        row->addWidget(lbl);

        row->addSpacing(kGap);

        m_delaySlider = new GuardedSlider(Qt::Horizontal);
        m_delaySlider->setRange(0, 2000);
        m_delaySlider->setSingleStep(10);
        m_delaySlider->setPageStep(100);
        m_delaySlider->setAccessibleName("CW delay");
        m_delaySlider->setAccessibleDescription("CW break-in delay in milliseconds");
        applyPrimarySliderStyle(m_delaySlider);
        row->addWidget(m_delaySlider, 1);

        m_delayEdit = new QLineEdit("500");
        m_delayEdit->setFixedWidth(kValueW);
        m_delayEdit->setAlignment(Qt::AlignCenter);
        m_delayEdit->setValidator(new QIntValidator(0, 2000, m_delayEdit));
        m_delayEdit->setAccessibleName("CW delay value");
        m_delayEdit->setAccessibleDescription("CW break-in delay in milliseconds, 0 to 2000");
        row->addWidget(m_delayEdit);

        connect(m_delaySlider, &QSlider::valueChanged, this, [this](int v) {
            if (!m_delayEdit->hasFocus())
                m_delayEdit->setText(QString::number(v));
            if (!m_updatingFromModel && m_model)
                m_model->setCwDelay(v);
        });
        connect(m_delayEdit, &QLineEdit::editingFinished, this, [this]() {
            int v = qBound(0, m_delayEdit->text().toInt(), 2000);
            m_delayEdit->setText(QString::number(v));
            m_delaySlider->setValue(v);
        });

        vbox->addLayout(row);
    }

    // ── Speed: label + slider + inset value ─────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        auto* lbl = new QLabel("Speed:");
        AetherSDR::ThemeManager::instance().applyStyleSheet(lbl, "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
        lbl->setFixedWidth(kLeftColW);
        row->addWidget(lbl);

        row->addSpacing(kGap);

        m_speedSlider = new GuardedSlider(Qt::Horizontal);
        m_speedSlider->setRange(5, 100);
        m_speedSlider->setAccessibleName("CW speed");
        m_speedSlider->setAccessibleDescription("CW keying speed in words per minute");
        applyPrimarySliderStyle(m_speedSlider);
        row->addWidget(m_speedSlider, 1);

        m_speedEdit = new QLineEdit("20");
        m_speedEdit->setFixedWidth(kValueW);
        m_speedEdit->setAlignment(Qt::AlignCenter);
        m_speedEdit->setValidator(new QIntValidator(5, 100, m_speedEdit));
        m_speedEdit->setAccessibleName("CW speed value");
        m_speedEdit->setAccessibleDescription("CW keying speed in words per minute, 5 to 100");
        row->addWidget(m_speedEdit);

        connect(m_speedSlider, &QSlider::valueChanged, this, [this](int v) {
            if (!m_speedEdit->hasFocus())
                m_speedEdit->setText(QString::number(v));
            if (!m_updatingFromModel && m_model)
                m_model->setCwSpeed(v);
        });
        connect(m_speedEdit, &QLineEdit::editingFinished, this, [this]() {
            int v = qBound(m_speedSlider->minimum(), m_speedEdit->text().toInt(), m_speedSlider->maximum());
            m_speedEdit->setText(QString::number(v));
            m_speedSlider->setValue(v);
        });

        vbox->addLayout(row);
    }

    // Pitch shares Speed's columns; the keyer toggles have their own row
    // so Qt's font- and style-derived minimum widths fit the viewport.
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        auto* lbl = new QLabel("Pitch:");
        AetherSDR::ThemeManager::instance().applyStyleSheet(lbl,
            "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
        lbl->setFixedWidth(kLeftColW);
        row->addWidget(lbl);
        row->addSpacing(kGap);

        m_pitchSlider = new GuardedSlider(Qt::Horizontal);
        m_pitchSlider->setRange(m_pitchMinHz, m_pitchMaxHz);
        m_pitchSlider->setSingleStep(m_pitchStepHz);
        m_pitchSlider->setPageStep(m_pitchStepHz * 10);
        m_pitchSlider->setValue(600);
        m_pitchSlider->setAccessibleName("CW pitch");
        m_pitchSlider->setAccessibleDescription("CW sidetone pitch in Hz, 100 to 6000");
        applyPrimarySliderStyle(m_pitchSlider);
        row->addWidget(m_pitchSlider, 1);

        m_pitchEdit = new QLineEdit("600");
        m_pitchEdit->setAlignment(Qt::AlignCenter);
        m_pitchEdit->setFixedWidth(kValueW);
        m_pitchEdit->setAccessibleName("CW pitch frequency");
        m_pitchEdit->setAccessibleDescription("CW sidetone pitch in Hz, 100 to 6000");
        m_pitchEdit->setValidator(new QIntValidator(m_pitchMinHz, m_pitchMaxHz, m_pitchEdit));
        row->addWidget(m_pitchEdit);

        connect(m_pitchSlider, &QSlider::valueChanged,
                this, &PhoneCwApplet::commitCwPitch);
        connect(m_pitchEdit, &QLineEdit::editingFinished, this, [this] {
            commitCwPitch(m_pitchEdit->text().toInt());
        });

        vbox->addLayout(row);
    }

    // ── Sidetone: toggle button + slider + inset value ──────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        m_sidetoneBtn = new QPushButton("Sidetone");
        m_sidetoneBtn->setCheckable(true);
        m_sidetoneBtn->setFixedHeight(22);
        m_sidetoneBtn->setFixedWidth(kLeftColW);
        m_sidetoneBtn->setAccessibleName("CW sidetone");
        m_sidetoneBtn->setAccessibleDescription("Toggle CW sidetone monitor");
        row->addWidget(m_sidetoneBtn);

        row->addSpacing(kGap);

        m_sidetoneSlider = new GuardedSlider(Qt::Horizontal);
        m_sidetoneSlider->setRange(0, 100);
        m_sidetoneSlider->setAccessibleName("Sidetone volume");
        m_sidetoneSlider->setAccessibleDescription("CW sidetone monitor volume");
        applyPrimarySliderStyle(m_sidetoneSlider);
        row->addWidget(m_sidetoneSlider, 1);

        m_sidetoneEdit = new QLineEdit("50");
        m_sidetoneEdit->setFixedWidth(kValueW);
        m_sidetoneEdit->setAlignment(Qt::AlignCenter);
        m_sidetoneEdit->setValidator(new QIntValidator(0, 100, m_sidetoneEdit));
        m_sidetoneEdit->setAccessibleName("Sidetone volume value");
        m_sidetoneEdit->setAccessibleDescription("CW sidetone monitor volume, 0 to 100");
        row->addWidget(m_sidetoneEdit);

        connect(m_sidetoneBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_model)
                m_model->setCwSidetone(on);
            // Drive the local sidetone in lockstep with the radio's.
            emit sidetoneEnabledChanged(on);
        });

        connect(m_sidetoneSlider, &QSlider::valueChanged, this, [this](int v) {
            if (!m_sidetoneEdit->hasFocus())
                m_sidetoneEdit->setText(QString::number(v));
            if (!m_updatingFromModel && m_model)
                m_model->setMonGainCw(v);
            // Same volume for both radio (mon_gain_cw) and local sidetone.
            emit sidetoneVolumeChanged(v);
        });
        connect(m_sidetoneEdit, &QLineEdit::editingFinished, this, [this]() {
            int v = qBound(0, m_sidetoneEdit->text().toInt(), 100);
            m_sidetoneEdit->setText(QString::number(v));
            m_sidetoneSlider->setValue(v);
        });

        vbox->addLayout(row);
    }

    // ── L / R pan slider ─────────────────────────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        // L/R labels sit close to the slider ends, not in the wide left column
        auto* lLbl = new QLabel("L");
        lLbl->setStyleSheet(kDimLabelStyle);
        row->addWidget(lLbl);

        m_cwPanSlider = new GuardedSlider(Qt::Horizontal);
        m_cwPanSlider->setRange(0, 100);
        m_cwPanSlider->setValue(50);
        m_cwPanSlider->setAccessibleName("CW audio pan");
        m_cwPanSlider->setAccessibleDescription("CW monitor audio pan, left to right");
        applyPrimarySliderStyle(m_cwPanSlider);
        row->addWidget(m_cwPanSlider, 1);

        auto* rLbl = new QLabel("R");
        rLbl->setStyleSheet(kDimLabelStyle);
        row->addWidget(rLbl);

        connect(m_cwPanSlider, &QSlider::valueChanged, this, [this](int v) {
            if (!m_updatingFromModel && m_model)
                m_model->setMonPanCw(v);
        });
        // Double-click recenters the pan to 50 (center).
        m_cwPanSlider->installEventFilter(this);

        vbox->addLayout(row);
    }

    // ── Keyer toggles ──────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);

        m_breakinBtn = new QPushButton("Breakin");
        m_breakinBtn->setCheckable(true);
        m_breakinBtn->setFixedHeight(22);
        m_breakinBtn->setAccessibleName("CW break-in");
        m_breakinBtn->setAccessibleDescription("Toggle full break-in QSK mode");
        m_breakinBtn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        row->addWidget(m_breakinBtn, 1);

        m_iambicBtn = new QPushButton("Iambic");
        m_iambicBtn->setCheckable(true);
        m_iambicBtn->setFixedHeight(22);
        m_iambicBtn->setAccessibleName("Iambic keyer");
        m_iambicBtn->setAccessibleDescription("Toggle iambic paddle keyer mode");
        m_iambicBtn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        row->addWidget(m_iambicBtn, 1);

        // Opt-in: re-send the set break-in delay after every CW speed change so
        // SmartSDR's speed-linked QSK-floor walk can't drop an inline amp into
        // hot-switching (#5288). Off by default; persisted client-side.
        m_holdDelayBtn = new QPushButton("Hold Delay");
        m_holdDelayBtn->setCheckable(true);
        m_holdDelayBtn->setFixedHeight(22);
        m_holdDelayBtn->setAccessibleName("Hold break-in delay");
        // Scope the claim: this rides behind the speed commands THIS client
        // sends. A speed change made at the radio's front panel or by another
        // client arrives as status, and Principle II keeps us off that path, so
        // the delay still walks there. #5519's triage asked for the limit to be
        // stated so "Hold Delay" is not read as an absolute guarantee to an amp.
        m_holdDelayBtn->setAccessibleDescription(
            "Re-send the break-in delay you set after each CW speed change made "
            "here, so the radio's speed-linked QSK floor does not hot-switch an "
            "inline amplifier. Speed changes made at the radio or by another "
            "client are not covered.");
        m_holdDelayBtn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        row->addWidget(m_holdDelayBtn, 1);

        // Both blue toggles share one style call site — the hardcoded-colour
        // ratchet (tools/audit_colours.py) counts call sites, so a per-button
        // line would trip it even while reusing the same constants.
        for (auto* blueToggle : { m_iambicBtn, m_holdDelayBtn }) {
            AetherSDR::ButtonStyles::apply(blueToggle, "mic.select");   // build 771
        }

        connect(m_breakinBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_model)
                m_model->setCwBreakIn(on);
        });

        connect(m_iambicBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_model)
                m_model->setCwIambic(on);
        });

        connect(m_holdDelayBtn, &QPushButton::toggled, this, [this](bool on) {
            if (m_updatingFromModel)
                return;
            // Client-side preference, not radio state — persist it here and
            // hand the flag to the model (Constitution III: the radio has no
            // concept to store).
            AppSettings::instance().setValue("CwHoldBreakInDelay",
                                             on ? "True" : "False");
            AppSettings::instance().save();
            if (m_model)
                m_model->setHoldBreakInDelay(on);
            updateHoldDelayAffordance();
        });

        vbox->addLayout(row);
    }

    // ── APF: toggle button + level slider + inset value ─────────────────
    // The audio peaking filter was reachable only from the slice flag's DSP
    // tab, which is two clicks away and closes on focus loss.  CW operators
    // ride it constantly, so it belongs on the always-visible CW face next to
    // the other keying controls (#4879).  Same SliceModel as the DSP-tab pair,
    // so the two surfaces mirror each other with no bridging.
    {
        // The row lives in its own container so the capability gate can hide it
        // whole — see setHasAudioPeakingFilter().
        m_apfRow = new QWidget;
        m_apfRow->setObjectName(QStringLiteral("cwApfRow"));
        auto* row = new QHBoxLayout(m_apfRow);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(4);

        m_apfBtn = new QPushButton("APF");
        m_apfBtn->setCheckable(true);
        m_apfBtn->setFixedHeight(22);
        m_apfBtn->setFixedWidth(kLeftColW);
        // A stable id for the automation bridge, which addresses controls by
        // objectName before accessible name — see the note on makeDsp() in
        // VfoWidget.cpp.  The DSP-tab twin is "dspAPFBtn".
        m_apfBtn->setObjectName(QStringLiteral("cwApfBtn"));
        m_apfBtn->setAccessibleName("CW audio peaking filter");
        m_apfBtn->setAccessibleDescription(
            "Toggle the CW audio peaking filter on the active slice");
        m_apfBtn->setToolTip("CW audio peaking filter — narrows the audio "
                             "passband around the CW pitch frequency to improve S/N.");
        row->addWidget(m_apfBtn);

        row->addSpacing(kGap);

        m_apfSlider = new GuardedSlider(Qt::Horizontal);
        m_apfSlider->setObjectName(QStringLiteral("cwApfSlider"));
        m_apfSlider->setRange(0, 100);
        m_apfSlider->setValue(50);
        m_apfSlider->setAccessibleName("APF bandwidth");
        m_apfSlider->setAccessibleDescription("CW audio peaking filter bandwidth");
        m_apfSlider->setToolTip("Adjusts APF bandwidth. Higher values narrow the "
                                "peak for better CW selectivity. Enabled when APF is on.");
        applyPrimarySliderStyle(m_apfSlider);
        row->addWidget(m_apfSlider, 1);

        m_apfEdit = new QLineEdit("50");
        m_apfEdit->setFixedWidth(kValueW);
        m_apfEdit->setAlignment(Qt::AlignCenter);
        m_apfEdit->setValidator(new QIntValidator(0, 100, m_apfEdit));
        m_apfEdit->setAccessibleName("APF bandwidth value");
        m_apfEdit->setAccessibleDescription("CW audio peaking filter bandwidth, 0 to 100");
        row->addWidget(m_apfEdit);

        // m_hasAudioPeakingFilter is checked on the OUTBOUND edge too, not
        // just in the sync. Hiding and disabling the row stops a person
        // driving it, but the automation bridge and any programmatic
        // setChecked() still reach the signal — and a verb this radio's
        // firmware cannot execute must not leave the client on any path.
        connect(m_apfBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_hasAudioPeakingFilter && m_slice)
                m_slice->setApf(on);
        });
        connect(m_apfSlider, &QSlider::valueChanged, this, [this](int v) {
            if (!m_apfEdit->hasFocus())
                m_apfEdit->setText(QString::number(v));
            if (!m_updatingFromModel && m_hasAudioPeakingFilter && m_slice)
                m_slice->setApfLevel(v);
        });
        connect(m_apfEdit, &QLineEdit::editingFinished, this, [this]() {
            const int v = qBound(0, m_apfEdit->text().toInt(), 100);
            m_apfEdit->setText(QString::number(v));
            m_apfSlider->setValue(v);
        });

        vbox->addWidget(m_apfRow);
    }

    // One setStyleSheet() site per style for the whole CW face, since
    // tools/audit_colours.py ratchets on call sites. The two pan labels keep
    // kDimLabelStyle; m_iambicBtn is styled with m_holdDelayBtn in
    // buildCwPanel()'s kBlueActive loop.
    for (QPushButton* btn : {m_sidetoneBtn, m_breakinBtn, m_apfBtn})
        AetherSDR::ButtonStyles::apply(btn, "mic.toggle");   // build 771
    for (QLineEdit* edit : {m_delayEdit, m_speedEdit, m_pitchEdit, m_sidetoneEdit, m_apfEdit})
        edit->setStyleSheet(kInsetEditStyle);

    // No slice is bound until AppletPanel::setSlice runs, so start the row
    // inert rather than showing controls that would silently go nowhere.
    syncApfFromSlice();
}

// ── Mode switching ───────────────────────────────────────────────────────────

void PhoneCwApplet::setTransmitControlsAvailable(bool available)
{
    if (m_transmitControlsAvailable == available) { return; }
    m_transmitControlsAvailable = available;
    // Pitch and APF are receive controls too, so their CW face remains usable.
    const QList<QWidget*> controls{m_phonePanel, m_delaySlider, m_delayEdit,
        m_speedSlider, m_speedEdit, m_sidetoneBtn, m_sidetoneSlider,
        m_sidetoneEdit, m_cwPanSlider, m_breakinBtn, m_iambicBtn, m_holdDelayBtn};
    for (QWidget* control : controls) {
        if (!available) {
            control->setProperty("transmitAvailableTooltip", control->toolTip());
            control->setProperty("transmitAvailableDescription", control->accessibleDescription());
        }
        control->setEnabled(available);
        control->setToolTip(available
            ? control->property("transmitAvailableTooltip").toString()
            : tr("Transmit controls are unavailable on this receive-only radio"));
        control->setAccessibleDescription(available
            ? control->property("transmitAvailableDescription").toString()
            : tr("Transmit controls are unavailable on this receive-only radio"));
    }
}

void PhoneCwApplet::setMode(const QString& mode)
{
    // A Flex reports bare "CW"; an Icom spells the same mode CWU, and CWL is
    // the reverse-side one. All three drive this applet. (The HL2 reported
    // CWU as well until Hl2Backend::setSliceMode began collapsing it onto CW;
    // Icom still does, so nothing is removed here.)
    // ANAN-100D port (operator, 31.10): this applet is the microphone only;
    // it no longer turns into the CW page in CW (the radio keyer has its own
    // CW applet). The CW page stays built but is never shown.
    Q_UNUSED(mode);
    m_stack->setCurrentIndex(0);
}

// ── Model binding ────────────────────────────────────────────────────────────

void PhoneCwApplet::setTransmitModel(TransmitModel* model)
{
    m_model = model;
    if (!m_model) return;

    // "Hold break-in delay" is a client-side opt-in (default off): seed the
    // model and the button from AppSettings once, at bind time. syncCwFromModel
    // reflects it thereafter; the button's own toggled handler writes it back.
    {
        const bool hold = AppSettings::instance()
                              .value("CwHoldBreakInDelay", "False")
                              .toString() == "True";
        m_model->setHoldBreakInDelay(hold);
        const QSignalBlocker b(m_holdDelayBtn);
        m_holdDelayBtn->setChecked(hold);
        updateHoldDelayAffordance();
    }

    // ANAN-100D port: TX filter cut sliders follow the model.
    connect(m_model, &TransmitModel::txFilterCutoffChanged, this,
            [this](int, int) { syncTxFilterFromModel(); });
    syncTxFilterFromModel();

    // Phone signals
    connect(m_model, &TransmitModel::micStateChanged,
            this, &PhoneCwApplet::syncPhoneFromModel);
    connect(m_model, &TransmitModel::stateChanged,
            this, &PhoneCwApplet::applyLevelMeterReceiveGate);
    connect(m_model, &TransmitModel::moxChanged,
            this, [this](bool) { applyLevelMeterReceiveGate(); });

    connect(m_model, &TransmitModel::micProfileListChanged, this, [this]() {
        m_updatingFromModel = true;
        const QSignalBlocker blocker(m_micProfileCombo);
        const QString current = m_micProfileCombo->currentText();
        m_micProfileCombo->clear();
        m_micProfileCombo->addItems(m_model->micProfileList());
        int idx = m_micProfileCombo->findText(m_model->activeMicProfile());
        if (idx >= 0) m_micProfileCombo->setCurrentIndex(idx);
        else if (!current.isEmpty()) {
            idx = m_micProfileCombo->findText(current);
            if (idx >= 0) m_micProfileCombo->setCurrentIndex(idx);
        }
        m_updatingFromModel = false;
    });

    // Host-modulating backend: PC is the only possible source, so show it and
    // take the choice away rather than offering jacks that do not exist.
    connect(m_model, &TransmitModel::hostModulationChanged, this, [this](bool on) {
        if (!m_micSourceCombo) return;
        m_updatingFromModel = true;
        const QSignalBlocker blocker(m_micSourceCombo);
        if (on) {
            m_micSourceCombo->clear();
            m_micSourceCombo->addItem(QStringLiteral("PC"));
            m_micSourceCombo->setCurrentIndex(0);
        }
        m_micSourceCombo->setEnabled(!on);
        m_micSourceCombo->setToolTip(
            on ? tr("This radio is modulated by AetherSDR, so the PC microphone "
                    "is the only input. The other sources are FlexRadio jacks.")
               : QString());
        if (on)
            applyRadioMicChoice();
        m_updatingFromModel = false;
    });

    connect(m_model, &TransmitModel::micInputListChanged, this, [this]() {
        m_updatingFromModel = true;
        const QSignalBlocker blocker(m_micSourceCombo);
        const QString current = m_model->micSelection();
        m_micSourceCombo->clear();
        m_micSourceCombo->addItems(m_model->micInputList());
        int idx = m_micSourceCombo->findText(current);
        if (idx >= 0) m_micSourceCombo->setCurrentIndex(idx);
        applyRadioMicChoice();
        m_updatingFromModel = false;
    });

    // CW signals — phoneStateChanged covers CW field updates too
    connect(m_model, &TransmitModel::phoneStateChanged,
            this, &PhoneCwApplet::syncCwFromModel);
    // holdBreakInDelay is a UI-only opt-in and rides its own signal, not
    // phoneStateChanged — keep the button mirroring the model whatever moves it.
    connect(m_model, &TransmitModel::holdBreakInDelayChanged, this,
            [this](bool on) {
        const QSignalBlocker b(m_holdDelayBtn);
        m_holdDelayBtn->setChecked(on);
        updateHoldDelayAffordance();
    });
    // Arming is what actually decides whether the toggle is protecting anything,
    // and it moves independently of the checked state — on the operator's first
    // delay, and on every disconnect. Mirror it too, or the button keeps showing
    // the state it had when it was last toggled.
    connect(m_model, &TransmitModel::holdBreakInDelayArmedChanged, this,
            [this](bool) { updateHoldDelayAffordance(); });

    syncPhoneFromModel();
    syncCwFromModel();
}

// ── Slice binding ────────────────────────────────────────────────────────────

void PhoneCwApplet::setSlice(SliceModel* slice)
{
    // Disconnect before re-binding.  This is the whole slice→applet edge, and
    // the applet owns every connection on it, so a blanket disconnect is exact.
    if (m_slice)
        disconnect(m_slice, nullptr, this, nullptr);

    m_slice = slice;

    if (m_slice) {
        connect(m_slice, &SliceModel::receiveDspRequested, this, [this] {
            if (m_slice && m_slice->receiveControlsConfirmed()) { syncApfFromSlice(); }
        }, Qt::QueuedConnection);
        connect(m_slice, &SliceModel::modeChanged,
                this, &PhoneCwApplet::setMode);
        // Radio-side echo drives the UI; the button below only requests
        // (Principle II).  Both edges land here, so an APF change made from
        // the DSP tab, another Multi-Flex client, or the front panel shows up
        // on this face too.
        connect(m_slice, &SliceModel::apfChanged,
                this, &PhoneCwApplet::syncApfFromSlice);
        connect(m_slice, &SliceModel::apfLevelChanged,
                this, &PhoneCwApplet::syncApfFromSlice);
        setMode(m_slice->mode());
    }

    syncApfFromSlice();
}

void PhoneCwApplet::setHasAudioPeakingFilter(bool has)
{
    // APF's ONLY effect is `slice set <n> apf=`. That is a Flex firmware verb,
    // not "any radio-side DSP" — Icom declares hasRadioSideDsp for NR/NB/notch
    // and has no APF register, which is why this row is behind
    // hasAudioPeakingFilter rather than hasRadioSideDsp (HERMES §17).
    //
    // Rides capabilitiesChanged, which repeats on every edge, so bail on no-op.
    if (m_hasAudioPeakingFilter == has)
        return;
    m_hasAudioPeakingFilter = has;
    syncApfFromSlice();
}

void PhoneCwApplet::syncApfFromSlice()
{
    if (!m_apfBtn) return;

    // Hidden, not merely disabled, on a radio with no audio peaking filter —
    // matching VfoWidget::applyRadioSideDspVisibility(), which hides rather
    // than greys the DSP grid's buttons. A disabled control still claims the
    // feature exists here and is simply unavailable right now, which is the
    // wrong thing to tell someone on an Icom.
    if (m_apfRow)
        m_apfRow->setVisible(m_hasAudioPeakingFilter);

    const bool bound = m_hasAudioPeakingFilter && !m_slice.isNull();
    const bool on    = bound && m_slice->apfOn();
    const int  level = bound ? m_slice->apfLevel() : 50;

    m_updatingFromModel = true;
    m_apfBtn->setEnabled(bound);
    m_apfBtn->setChecked(on);
    // The level row follows the filter's engagement, radio echo included — a
    // slider that talks to a disengaged filter reads as "APF is broken" (#4658).
    m_apfSlider->setEnabled(bound && on);
    m_apfEdit->setEnabled(bound && on);
    m_apfSlider->setValue(level);
    if (!m_apfEdit->hasFocus() || (m_slice && m_slice->receiveControlsConfirmed()))
        m_apfEdit->setText(QString::number(level));
    m_updatingFromModel = false;
}

// ── Phone sync ───────────────────────────────────────────────────────────────

void PhoneCwApplet::syncPhoneFromModel()
{
    if (!m_model) return;
    m_updatingFromModel = true;

    {
        const QSignalBlocker blocker(m_micSourceCombo);
        int idx = m_micSourceCombo->findText(m_model->micSelection());
        if (idx >= 0) m_micSourceCombo->setCurrentIndex(idx);
    }

    // A genuine selectable PC input is Flex client audio and therefore owns
    // PcMicGain.  On Icom/HL2 the single "PC" label is synthetic: the backend
    // still owns and reports its modulation level, so adopt that radio value.
    const bool clientOwnsGain =
        m_radeActive
        || (m_selectableMicInputs
            && m_model->micSelection() == QLatin1String("PC"));
    const QSignalBlocker micLevelBlocker(m_micLevelSlider);
    if (clientOwnsGain) {
        int pcGain = AppSettings::instance().value("PcMicGain", 100).toInt();
        m_micLevelSlider->setValue(pcGain);
        m_micLevelLabel->setText(QStringLiteral("%1%").arg(pcGain));
    } else {
        m_micLevelSlider->setValue(m_model->micLevel());
        m_micLevelLabel->setText(QStringLiteral("%1%").arg(m_model->micLevel()));
    }
    // Held, not merely set once: setSelectableMicInputs(false) unlights +ACC,
    // and a refresh must not light a dimmed control back up from a model value
    // that belongs to a radio whose inputs this client cannot select.
    // ANAN-100D port (operator: "the 20dB button keeps switching itself off
    // when I press other buttons"): in radio-mic mode this button is the
    // radio's +20 dB mic boost, and this unblocked setChecked(false) -- the
    // Flex +ACC state, always false here -- fired toggled(false), whose
    // handler stored AnanMicBoost = False on every phone-state refresh.
    // applyRadioMicChoice() sets it from AnanMicBoost instead.
    if (!radioMicMode())
        m_accBtn->setChecked(m_selectableMicInputs && m_model->micAcc());
    applyRadioMicChoice();
    m_procBtn->setChecked(m_model->speechProcessorEnable());

    {
        int level = m_model->speechProcessorLevel();
        int pos = qBound(m_procSlider->minimum(), level, m_procSlider->maximum());
        m_procSlider->setValue(pos);
    }

    { const QSignalBlocker b(m_daxBtn); m_daxBtn->setChecked(m_model->daxOn()); }
    m_monBtn->setChecked(m_model->sbMonitor());
    m_monSlider->setValue(m_model->monGainSb());
    m_monLabel->setText(QStringLiteral("%1%").arg(m_model->monGainSb()));

    {
        const QSignalBlocker blocker(m_micProfileCombo);
        int idx = m_micProfileCombo->findText(m_model->activeMicProfile());
        if (idx >= 0) m_micProfileCombo->setCurrentIndex(idx);
    }

    m_updatingFromModel = false;
}

// ── CW sync ──────────────────────────────────────────────────────────────────

// "Hold Delay" has three states, not two: off, on-and-holding-a-delay, and
// on-but-holding-nothing. The third is reachable every session — the preference
// is persisted in AppSettings, the held delay is cleared by
// TransmitModel::resetState() on every disconnect — and on a feature whose whole
// job is keeping an amplifier's relay out of QSK, a checked button that is
// silently inert is the wrong thing to show (#5288 review, blocker 1).
//
// Styled by property selector so the ratchet stays flat; the tooltip and the
// accessible description carry the same distinction for non-visual use.
void PhoneCwApplet::updateHoldDelayAffordance()
{
    if (!m_holdDelayBtn || !m_transmitControlsAvailable) return;
    const bool on    = m_model && m_model->holdBreakInDelay();
    const bool armed = m_model && m_model->holdBreakInDelayArmed();
    const bool unarmed = on && !armed;

    if (m_holdDelayBtn->property("holdUnarmed").toBool() != unarmed) {
        m_holdDelayBtn->setProperty("holdUnarmed", unarmed);
        // A dynamic property does not restyle an already-polished widget.
        m_holdDelayBtn->style()->unpolish(m_holdDelayBtn);
        m_holdDelayBtn->style()->polish(m_holdDelayBtn);
    }

    m_holdDelayBtn->setToolTip(
        !on ? tr("Off: the radio's speed-linked QSK floor may move the break-in "
                 "delay when you change CW speed.")
        : unarmed ? tr("On, but holding nothing yet — set a break-in delay and it "
                       "will be re-sent after each CW speed change you make here. "
                       "The held value is cleared when the radio disconnects.")
        : tr("Holding %1 ms: re-sent after each CW speed change made here. Speed "
             "changes made at the radio or by another client are not covered.")
             .arg(m_model->cwDelay()));
}

void PhoneCwApplet::syncCwFromModel()
{
    if (!m_model) return;
    m_updatingFromModel = true;

    m_delaySlider->setValue(m_model->cwDelay());
    // hasFocus() guards prevent clobbering a value the user is mid-edit;
    // the slider setValue above drives the non-focus setText via valueChanged.
    if (!m_delayEdit->hasFocus())
        m_delayEdit->setText(QString::number(m_model->cwDelay()));

    m_speedSlider->setValue(m_model->cwSpeed());
    if (!m_speedEdit->hasFocus())
        m_speedEdit->setText(QString::number(m_model->cwSpeed()));

    m_sidetoneBtn->setChecked(m_model->cwSidetone());
    m_sidetoneSlider->setValue(m_model->monGainCw());
    if (!m_sidetoneEdit->hasFocus())
        m_sidetoneEdit->setText(QString::number(m_model->monGainCw()));

    m_cwPanSlider->setValue(m_model->monPanCw());

    m_breakinBtn->setChecked(m_model->cwBreakIn());
    m_iambicBtn->setChecked(m_model->cwIambic());
    m_holdDelayBtn->setChecked(m_model->holdBreakInDelay());
    updateHoldDelayAffordance();

    m_pitchSlider->setValue(m_model->cwPitch());
    if (!m_pitchEdit->hasFocus() || m_model->confirmsReceiveCwPitch())
        m_pitchEdit->setText(QString::number(m_model->cwPitch()));

    m_updatingFromModel = false;
}

// ── RADE state ───────────────────────────────────────────────────────────────

void PhoneCwApplet::setRadeActive(bool on)
{
    if (m_radeActive == on) return;
    m_radeActive = on;
    // Refresh slider to show PcMicGain when RADE is active (client-authoritative)
    // or the radio's mic_level when reverting to a hardware mic path.
    syncPhoneFromModel();
    applyLevelMeterReceiveGate();
    if (!on) {
        m_levelGauge->setValue(-150.0f);
        m_levelGauge->setPeakValue(-150.0f);
    }
}

// ── Meter updates ────────────────────────────────────────────────────────────

void PhoneCwApplet::updateMeters(float micLevel, float compLevel,
                                  float micPeak, float compPeak)
{
    Q_UNUSED(compLevel);
    Q_UNUSED(compPeak);

    // Suppress every mic level source while receiving when the user disables
    // the level meter during receive.
    if (m_model && !m_model->metInRx() && !m_model->isTransmitting()) {
        applyLevelMeterReceiveGate();
        return;
    }

    m_levelGauge->setValue(micLevel);
    m_levelGauge->setPeakValue(micPeak);
    // Compression gauge is now driven exclusively by updateCompression()
}

void PhoneCwApplet::applyLevelMeterReceiveGate()
{
    if (m_model && !m_model->metInRx() && !m_model->isTransmitting()) {
        m_levelGauge->setValue(-150.0f);
        m_levelGauge->setPeakValue(-150.0f);
    }
}

void PhoneCwApplet::resetLevelMeter()
{
    m_levelGauge->setValueImmediate(kLevelGaugeFloorDbfs);
    m_levelGauge->clearPeak();
}

// ANAN fork build 758 (operator, 26.11): see the header.
void PhoneCwApplet::setMultiMeterShown(bool shown)
{
    m_multiMeterShown = shown;
    // Build 766 (operator, 26.11: "ALC is enough -- hide ALC Gain with the
    // multi meter too"): shown only for a radio that drives it.
    if (m_alcGainGauge) {
        const bool want = m_hasAlcGainMeter && !shown;
        if (m_alcGainGauge->isVisible() != want)
            m_alcGainGauge->setVisible(want);
    }
    for (QWidget* w : {static_cast<QWidget*>(m_compGauge),
                       static_cast<QWidget*>(m_alcGaugePhone),
                       static_cast<QWidget*>(m_alcGaugeCw)}) {
        if (w && w->isHidden() != shown)
            w->setVisible(!shown);
    }
    // The applet's height follows its layout; a floating window is resized
    // to the new height (its width kept).
    updateGeometry();
    if (QWidget* top = window(); top && top->inherits("AetherSDR::FloatingContainerWindow")) {
        QTimer::singleShot(0, top, [top] {
            top->resize(top->width(), top->sizeHint().height());
        });
    }
}

void PhoneCwApplet::setCompressionMaximumDb(float maximum)
{
    // ANAN fork build 742: the face is fixed at 0 .. -30 dB (operator), the
    // radio's own maximum is not used.
    Q_UNUSED(maximum);
}

void PhoneCwApplet::updateCompression(float compPeak)
{
    // MeterModel exposes a positive physical amount; the face fills in reverse.
    const float compressionDb = qBound(0.0f, compPeak, m_compressionMaximumDb);
    m_compGauge->setValue(compressionDb);   // build 742: grows to the right
}

void PhoneCwApplet::updateAlcGain(float gainDb)
{
    if (!m_alcGainGauge) {
        return;
    }
    // No clamp here: HGauge clamps to its own range, so a reduction deeper
    // than the -20 dB floor renders as an empty bar.
    m_alcGainGauge->setValue(gainDb);
}

void PhoneCwApplet::resetAlcGain()
{
    if (!m_alcGainGauge) {
        return;
    }
    // THE FACE FLOOR, NOT ZERO, and the distinction is the whole point of
    // hasAlcGainValue(). This face runs -20..+40, so HGauge renders 0 dB as a
    // bar one third full -- and 0 dB is also a real reading, "the ALC is
    // holding at unity". Driving to 0 on unkey, on disconnect and as the first
    // thing shown after a TX-slice change therefore painted a confident
    // measurement in the one state where nothing has been measured. resetAlc()
    // beside it drives to its own floor for the same reason; an empty bar is
    // the only rendering of "no reading" this widget has.
    m_alcGainGauge->setValueImmediate(kAlcGainGaugeMinDb);
    m_alcGainGauge->clearPeak();
}

void PhoneCwApplet::setHasAlcGainMeter(bool has)
{
    if (m_hasAlcGainMeter == has) {
        return;
    }
    m_hasAlcGainMeter = has;
    if (!m_alcGainGauge) {
        return;
    }
    // Discard the departing radio's last gain before hiding, for the same
    // reason setMicLevelMeterState() resets the Level gauge at the lifecycle
    // boundary: a reading kept behind a hidden widget comes back as the next
    // radio's when the gauge is shown again.
    if (!has) {
        resetAlcGain();
    }
    m_alcGainGauge->setVisible(has && !m_multiMeterShown);   // build 766
}

void PhoneCwApplet::setAlcMeterUnit(const QString& unit)
{
    if (unit == m_alcMeterUnit) {
        return;
    }
    if (unit != QLatin1String("Percent") && unit != QLatin1String("dBFS")) {
        return;
    }
    m_alcMeterUnit = unit;
    const bool percent = unit == QLatin1String("Percent");
    const QVector<HGauge::Tick> ticks = percent
        ? QVector<HGauge::Tick>{{0, "0"}, {25, "25"}, {50, "50"}, {75, "75"}, {100, "100"}}
        : QVector<HGauge::Tick>{{-20, "-20"}, {-15, "-15"}, {-10, "-10"}, {-5, "-5"}, {0, "0"}};
    for (HGauge* gauge : {m_alcGaugePhone, m_alcGaugeCw}) {
        if (!gauge) {
            continue;
        }
        gauge->setUnit(percent ? QStringLiteral("%") : QStringLiteral("dBFS"));
        gauge->setRange(percent ? 0.0f : -20.0f, percent ? 100.0f : 0.0f,
                        percent ? 85.0f : -3.0f, ticks);
        gauge->setAccessibleDescription(percent
            ? tr("Automatic level control — radio-reported percent")
            : tr("Automatic level control — post-software-ALC peak (dBFS)"));
        gauge->setHoverValueFormatter(percent
            ? std::function<QString(float)>([](float value) {
                return QStringLiteral("%1 %").arg(QString::number(value, 'f', 1));
              }) : alcHoverFormatter());
    }
    // A unit change invalidates the old animation coordinates immediately.
    const float floor = percent ? 0.0f : kAlcGaugeFloorDbfs;
    for (HGauge* gauge : {m_alcGaugePhone, m_alcGaugeCw}) {
        if (gauge) {
            gauge->setValueImmediate(floor);
            gauge->clearPeak();
        }
    }
}

void PhoneCwApplet::setAlcGaugeAsMod(bool mod)
{
    for (HGauge* gauge : {m_alcGaugePhone, m_alcGaugeCw}) {
        if (!gauge)
            continue;
        gauge->setLabel(mod ? QStringLiteral("MOD") : QStringLiteral("ALC"));
        gauge->setToolTip(mod
            ? tr("FreeDV: speech level into the encoder, dB below the full scale of its input.\n"
                 "Set MIC so that speech peaks reach -6 .. -1 dB.")
            : QString());
        gauge->clearPeak();
    }
}

void PhoneCwApplet::resetAlc()
{
    const float floor = m_alcMeterUnit == QLatin1String("Percent") ? 0.0f : -20.0f;
    for (HGauge* gauge : {m_alcGaugePhone, m_alcGaugeCw}) {
        if (gauge) {
            gauge->setValue(floor);
            gauge->clearPeak();
        }
    }
}

void PhoneCwApplet::updateAlc(float alc)
{
    // Single source (MeterModel::alcValueChanged) → both panel mirrors.
    // HGauge clamps to the capability-selected native range: percent for
    // Icom and the existing dBFS range for host ALC.
    if (m_alcGaugePhone) m_alcGaugePhone->setValue(alc);
    if (m_alcGaugeCw)    m_alcGaugeCw->setValue(alc);
}

bool PhoneCwApplet::eventFilter(QObject* obj, QEvent* ev)
{
    if (obj == m_cwPanSlider && ev->type() == QEvent::MouseButtonDblClick) {
        m_cwPanSlider->setValue(50);
        return true;
    }
    return QWidget::eventFilter(obj, ev);
}

// ANAN fork build 1074: the VOX row (see the header).
void PhoneCwApplet::setVoxSettingsShown(bool shown)
{
    if (!m_voxBox)
        return;
    m_voxBox->setVisible(shown);
    if (!shown && m_voxBtn && m_voxBtn->isChecked())
        m_voxBtn->setChecked(false);   // hidden VOX does not keep keying
}

bool PhoneCwApplet::voxEnabled() const
{
    return m_voxBtn && m_voxBox && m_voxBtn->isChecked() && !m_voxBox->isHidden();
}

int PhoneCwApplet::voxThresholdDb() const
{
    return m_voxLevelSlider ? m_voxLevelSlider->value() : -30;
}

int PhoneCwApplet::voxHangMs() const
{
    return m_voxHangSlider ? m_voxHangSlider->value() : 300;
}

bool PhoneCwApplet::antiVoxEnabled() const
{
    return m_antiVoxBtn && m_antiVoxBtn->isChecked();
}

int PhoneCwApplet::antiVoxDb() const
{
    return m_antiVoxSlider ? m_antiVoxSlider->value() : 10;
}

void PhoneCwApplet::setVoxKeyed(bool keyed)
{
    if (!m_voxBtn)
        return;
    m_voxBtn->setText(keyed ? QStringLiteral("VOX TX") : QStringLiteral("VOX"));
}

} // namespace AetherSDR
