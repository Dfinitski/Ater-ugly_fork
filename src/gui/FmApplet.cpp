#include "FmApplet.h"
#include "CtcssToneLabel.h"   // the tone list popup style

#include "core/AppSettings.h"
#include "core/CtcssTones.h"
#include "core/ThemeManager.h"
#include "core/backends/anan/AnanFmState.h"
#include "models/RadioModel.h"
#include "models/TransmitModel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QAbstractItemView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVariantMap>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

namespace keys = anan::fmkeys;

// The ROT / GHE tiles' styles (RotatorApplet.cpp), so the applets look alike.
const QString kButtonStyle = QStringLiteral(
    "QPushButton { background: {{color.toggle.background}}; "
    "border: 1px solid {{color.toggle.border}}; border-radius: 3px; "
    "padding: 2px 4px; font-size: 10px; font-weight: bold; "
    "color: {{color.toggle.foreground}}; text-align: center; }"
    "QPushButton:hover { background: {{color.background.2}}; }"
    "QPushButton:disabled { color: {{color.toggle.foreground.disabled}}; "
    "background: {{color.toggle.background.disabled}}; "
    "border: 1px solid {{color.toggle.border.disabled}}; }"
    "QPushButton:checked { "
    "background-color: {{color.toggle.success.background.checked}}; "
    "color: {{color.toggle.success.foreground.checked}}; "
    "border: 1px solid {{color.toggle.success.border.checked}}; }");

const QString kLabelStyle = QStringLiteral(
    "color: {{color.text.label}}; font-size: 10px; font-weight: bold;");

const QString kSectionStyle = QStringLiteral(
    "color: {{color.text.label}}; font-size: 10px; font-weight: bold; "
    "border-bottom: 1px solid {{color.border.strong}}; padding-bottom: 1px;");

const QString kFieldStyle =
    QStringLiteral("background: {{color.background.1}}; "
                   "border: 1px solid {{color.background.1}}; border-radius: 3px; "
                   "padding: 2px 4px; color: {{color.text.primary}}; font-size: 10px;");

const QString kCheckStyle = QStringLiteral(
    "QCheckBox { color: {{color.text.primary}}; font-size: 10px; }");

QString textStyle(const QString& colourToken, bool bold = false)
{
    return QStringLiteral("color: {{%1}}; font-size: 10px;%2")
        .arg(colourToken, bold ? QStringLiteral(" font-weight: bold;") : QString());
}

// The usual repeater offsets. Which band uses which, and the direction, are
// the region's: the per-band memory keeps what the operator chose.
struct OffsetPreset {
    double hz;
    const char* label;
};
constexpr OffsetPreset kOffsets[] = {
    {100'000.0,    "100 kHz (10 m)"},
    {500'000.0,    "500 kHz (6 m)"},
    {600'000.0,    "600 kHz (2 m, 6 m)"},
    {1'000'000.0,  "1 MHz (6 m)"},
    {1'600'000.0,  "1.6 MHz (1.25 m)"},
    {1'700'000.0,  "1.7 MHz (6 m)"},
    {5'000'000.0,  "5 MHz (70 cm)"},
    {7'600'000.0,  "7.6 MHz (70 cm)"},
    {6'000'000.0,  "6 MHz (23 cm)"},
    {12'000'000.0, "12 MHz (23 cm)"},
    {20'000'000.0, "20 MHz (23 cm)"},
    {28'000'000.0, "28 MHz (23 cm)"},
};
constexpr int kOffsetCount = static_cast<int>(sizeof(kOffsets) / sizeof(kOffsets[0]));

QString fmtMhz(double hz)
{
    return QString::number(hz / 1e6, 'f', 4);
}

QString fmtOffset(double hz)
{
    const double a = std::fabs(hz);
    if (a >= 1e6)
        return QString::number(a / 1e6, 'f', a >= 10e6 ? 1 : 2) + QStringLiteral(" MHz");
    return QString::number(a / 1e3, 'f', 0) + QStringLiteral(" kHz");
}

// Build 1231 (operator, 31.12: "the tone list opens as a long sheet; about
// six values visible, scrolled with the mouse wheel"): a scrolling list of
// six rows under the field (combobox-popup: 0 -- the style's own popup shows
// every item and ignores maxVisibleItems), the RX applet's tone scroll bar.
constexpr int kTonePopupRows = 6;

QString toneComboStyle()
{
    // Build 1232: a disabled list (the TX tone with "= RX") readable, greyed.
    return QStringLiteral("QComboBox { %1 } QComboBox:disabled { color: {{color.text.disabled}}; }")
               .arg(kFieldStyle)
           + ctcssToneComboStyleRules();
}

void fillTones(QComboBox* c)
{
    c->setMaxVisibleItems(kTonePopupRows);
    c->view()->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    for (const CtcssTone& t : kCtcssTones) {
        const QString text = QString::number(t.frequency, 'f', 1) + QStringLiteral(" Hz");
        c->addItem(text, t.frequency);
    }
}

void selectTone(QComboBox* c, double hz)
{
    int best = 0;
    double bestErr = 1e9;
    for (int i = 0; i < c->count(); ++i) {
        const double e = std::fabs(c->itemData(i).toDouble() - hz);
        if (e < bestErr) {
            bestErr = e;
            best = i;
        }
    }
    QSignalBlocker b(c);
    c->setCurrentIndex(best);
}

// Build 1233 (operator, 31.12, a screenshot: every number field empty, a bar
// at its start, nothing could be typed): the fields had the tiles' line-edit
// style with the arrows taken off, and the edit part came out a bar wide.
// Now as the DIV applet's fields, which work: the native field and arrows,
// only the colour and the size styled, 20 px high.
const QString kSpinStyle = QStringLiteral(
    "QAbstractSpinBox { color: {{color.text.primary}}; font-size: 11px; }"
    "QAbstractSpinBox:disabled { color: {{color.text.disabled}}; }");

QSpinBox* makeSpin(QWidget* parent, int lo, int hi, int step, const QString& suffix, int minWidth)
{
    auto* s = new QSpinBox(parent);
    s->setRange(lo, hi);
    s->setSingleStep(step);
    s->setSuffix(suffix);
    s->setFixedHeight(20);
    s->setMinimumWidth(minWidth);
    ThemeManager::instance().applyStyleSheet(s, kSpinStyle);
    return s;
}

QPushButton* makeButton(const QString& text, QWidget* parent, bool checkable)
{
    auto* b = new QPushButton(text, parent);
    b->setCheckable(checkable);
    ThemeManager::instance().applyStyleSheet(b, kButtonStyle);
    return b;
}

QLabel* makeLabel(const QString& text, QWidget* parent, const QString& style = kLabelStyle)
{
    auto* l = new QLabel(text, parent);
    ThemeManager::instance().applyStyleSheet(l, style);
    return l;
}

QString tf(bool on)
{
    return on ? QStringLiteral("True") : QStringLiteral("False");
}

// The poll restyles its labels only when the style changes.
void styleOnce(QWidget* w, const QString& css)
{
    if (w->property("fmCss").toString() == css)
        return;
    w->setProperty("fmCss", css);
    ThemeManager::instance().applyStyleSheet(w, css);
}

} // namespace

FmApplet::FmApplet(QWidget* parent) : QWidget(parent)
{
    buildUI();
    loadSettings();
    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(200);
    connect(m_pollTimer, &QTimer::timeout, this, &FmApplet::poll);
    m_pollTimer->start();
    m_1750Timer = new QTimer(this);
    m_1750Timer->setSingleShot(true);
    connect(m_1750Timer, &QTimer::timeout, this, &FmApplet::end1750Now);
    // The scan is not kept: a new session starts without it.
    anan::AnanFmState::instance().scanWanted.store(false, std::memory_order_relaxed);
    poll();
}

void FmApplet::buildUI()
{
    auto& tm = ThemeManager::instance();
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(4, 4, 4, 4);
    outer->setSpacing(4);

    // Deviation (transmit and receive).
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        row->addWidget(makeLabel(QStringLiteral("Deviation"), this));
        m_dev5Btn = makeButton(QStringLiteral("5 kHz"), this, true);
        m_dev25Btn = makeButton(QStringLiteral("2.5 kHz"), this, true);
        m_dev5Btn->setToolTip(QStringLiteral("Wide FM: 5 kHz peak deviation (25 kHz channels)."));
        m_dev25Btn->setToolTip(QStringLiteral("Narrow FM: 2.5 kHz peak deviation (12.5 kHz channels)."));
        row->addWidget(m_dev5Btn, 1);
        row->addWidget(m_dev25Btn, 1);
        outer->addLayout(row);
        connect(m_dev5Btn, &QPushButton::clicked, this, [this] {
            m_dev5Btn->setChecked(true);
            m_dev25Btn->setChecked(false);
            saveSettings();
        });
        connect(m_dev25Btn, &QPushButton::clicked, this, [this] {
            m_dev25Btn->setChecked(true);
            m_dev5Btn->setChecked(false);
            saveSettings();
        });
    }

    // ── Receive ──
    outer->addWidget(makeLabel(QStringLiteral("RECEIVE"), this, kSectionStyle));
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        m_rxSqlBtn = makeButton(QStringLiteral("TONE SQL"), this, true);
        m_rxSqlBtn->setToolTip(QStringLiteral(
            "CTCSS tone squelch: the receiver is heard only while the station sends this tone."));
        row->addWidget(m_rxSqlBtn);
        m_rxToneCombo = new QComboBox(this);
        fillTones(m_rxToneCombo);
        m_rxToneCombo->setToolTip(QStringLiteral("The tone the squelch opens on."));
        tm.applyStyleSheet(m_rxToneCombo, toneComboStyle());
        row->addWidget(m_rxToneCombo, 1);
        m_rxLamp = makeLabel(QString(), this, textStyle(QStringLiteral("color.text.label"), true));
        m_rxLamp->setMinimumWidth(64);
        m_rxLamp->setAlignment(Qt::AlignCenter);
        row->addWidget(m_rxLamp);
        outer->addLayout(row);
        connect(m_rxSqlBtn, &QPushButton::toggled, this, [this](bool) { saveSettings(); });
        connect(m_rxToneCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this](int) { saveSettings(); });
    }
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        m_scanBtn = makeButton(QStringLiteral("SCAN"), this, true);
        m_scanBtn->setToolTip(QStringLiteral(
            "Find the tone a station sends (any of the 50 standard tones, about a second)."));
        row->addWidget(m_scanBtn);
        m_heardLabel = makeLabel(QStringLiteral("Tone not scanned"), this, textStyle(QStringLiteral("color.text.primary")));
        row->addWidget(m_heardLabel, 1);
        m_useBtn = makeButton(QStringLiteral("Use"), this, false);
        m_useBtn->setToolTip(QStringLiteral("Take the tone heard for the squelch (and the transmitter)."));
        m_useBtn->setEnabled(false);
        row->addWidget(m_useBtn);
        outer->addLayout(row);
        connect(m_scanBtn, &QPushButton::toggled, this, [this](bool on) {
            anan::AnanFmState::instance().scanWanted.store(on, std::memory_order_relaxed);
            m_heardHz = 0.0;
            pushNow();
            poll();
        });
        connect(m_useBtn, &QPushButton::clicked, this, [this] {
            if (m_heardHz <= 0.0)
                return;
            selectTone(m_rxToneCombo, m_heardHz);
            if (!m_sameAsRxCheck->isChecked())
                selectTone(m_txToneCombo, m_heardHz);
            m_scanBtn->setChecked(false);
            saveSettings();
        });
    }
    m_notchCheck = new QCheckBox(QStringLiteral("Remove the tone from the audio"), this);
    m_notchCheck->setToolTip(QStringLiteral(
        "A notch on the tone in use (the squelch's, else the transmitter's) keeps the hum of the "
        "sub-audible tone out of the loudspeaker."));
    tm.applyStyleSheet(m_notchCheck, kCheckStyle);
    outer->addWidget(m_notchCheck);
    connect(m_notchCheck, &QCheckBox::toggled, this, [this](bool) { saveSettings(); });

    // ── Transmit ──
    outer->addWidget(makeLabel(QStringLiteral("TRANSMIT"), this, kSectionStyle));
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        m_txCtcssBtn = makeButton(QStringLiteral("CTCSS"), this, true);
        m_txCtcssBtn->setToolTip(QStringLiteral("Send a CTCSS tone with the voice (the repeater's access tone)."));
        row->addWidget(m_txCtcssBtn);
        m_txToneCombo = new QComboBox(this);
        fillTones(m_txToneCombo);
        tm.applyStyleSheet(m_txToneCombo, toneComboStyle());
        row->addWidget(m_txToneCombo, 1);
        m_sameAsRxCheck = new QCheckBox(QStringLiteral("= RX"), this);
        m_sameAsRxCheck->setToolTip(QStringLiteral("Send the receive tone."));
        tm.applyStyleSheet(m_sameAsRxCheck, kCheckStyle);
        row->addWidget(m_sameAsRxCheck);
        outer->addLayout(row);
        connect(m_txCtcssBtn, &QPushButton::toggled, this, [this](bool) { saveSettings(); });
        connect(m_txToneCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this](int) { saveSettings(); });
        connect(m_sameAsRxCheck, &QCheckBox::toggled, this, [this](bool) {
            syncEnables();
            saveSettings();
        });
    }
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        row->addWidget(makeLabel(QStringLiteral("Tone level"), this));
        m_tonePctSpin = makeSpin(this, 2, 30, 1, QStringLiteral(" %"), 64);
        m_tonePctSpin->setToolTip(QStringLiteral(
            "The tone's share of the deviation: 10 % is 500 Hz at 5 kHz, 250 Hz at 2.5 kHz."));
        row->addWidget(m_tonePctSpin);
        row->addStretch(1);
        outer->addLayout(row);
    }
    {
        // Build 1233: the 1750 Hz tone on its own row (the fields were squeezed).
        // Build 1234: a heading names it. Build 1235 (operator, 31.12: "why the
        // beep button -- it puts the radio on transmit at once; that is too
        // much. Keep the group name CALL TONE 1750 Hz, no explanation in
        // brackets; a check box named Beep instead of the button"): Beep sends
        // the 1750 Hz tone for the set length at the start of each FM
        // transmission, and never keys the transmitter.
        auto* head = makeLabel(QStringLiteral("CALL TONE 1750 Hz"), this, kSectionStyle);
        head->setToolTip(QStringLiteral(
            "Many European repeaters open on a short 1750 Hz beep sent at the start of a call "
            "(instead of, or as well as, a CTCSS tone)."));
        outer->addWidget(head);
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        m_beepCheck = new QCheckBox(QStringLiteral("Beep"), this);
        m_beepCheck->setToolTip(QStringLiteral(
            "At the start of every FM transmission (PTT, MOX) the 1750 Hz beep goes out for the "
            "length set, then the microphone. It does not key the transmitter by itself."));
        tm.applyStyleSheet(m_beepCheck, kCheckStyle);
        row->addWidget(m_beepCheck);
        row->addSpacing(6);
        row->addWidget(makeLabel(QStringLiteral("length"), this));
        m_1750MsSpin = makeSpin(this, 100, 5000, 100, QStringLiteral(" ms"), 80);
        m_1750MsSpin->setToolTip(QStringLiteral("How long the beep sounds at the start of a transmission."));
        row->addWidget(m_1750MsSpin);
        row->addWidget(makeLabel(QStringLiteral("level"), this));
        m_1750PctSpin = makeSpin(this, 5, 90, 5, QStringLiteral(" %"), 64);
        m_1750PctSpin->setToolTip(QStringLiteral(
            "The beep's level (% of full scale); it replaces the microphone while it sounds."));
        row->addWidget(m_1750PctSpin);
        row->addStretch(1);
        outer->addLayout(row);
        connect(m_beepCheck, &QCheckBox::toggled, this, [this](bool) { saveSettings(); });
        connect(m_tonePctSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) { saveSettings(); });
        connect(m_1750MsSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) { saveSettings(); });
        connect(m_1750PctSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) { saveSettings(); });
    }

    // ── Repeater ──
    outer->addWidget(makeLabel(QStringLiteral("REPEATER OFFSET"), this, kSectionStyle));
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        m_simplexBtn = makeButton(QStringLiteral("SIMPLEX"), this, true);
        m_minusBtn = makeButton(QStringLiteral("-"), this, true);
        m_plusBtn = makeButton(QStringLiteral("+"), this, true);
        m_simplexBtn->setToolTip(QStringLiteral("Transmit on the receive frequency."));
        m_minusBtn->setToolTip(QStringLiteral("Transmit the offset below the receive frequency."));
        m_plusBtn->setToolTip(QStringLiteral("Transmit the offset above the receive frequency."));
        m_minusBtn->setMinimumWidth(36);
        m_plusBtn->setMinimumWidth(36);
        row->addWidget(m_simplexBtn, 1);
        row->addWidget(m_minusBtn);
        row->addWidget(m_plusBtn);
        m_revBtn = makeButton(QStringLiteral("REV"), this, true);
        m_revBtn->setToolTip(QStringLiteral(
            "Reverse: listen on the repeater's input (the receiver moves by the offset, the "
            "transmitter goes to the output). Press again to return."));
        row->addWidget(m_revBtn);
        outer->addLayout(row);
        connect(m_simplexBtn, &QPushButton::clicked, this, [this] { setDirection(0, true); });
        connect(m_minusBtn, &QPushButton::clicked, this, [this] { setDirection(-1, true); });
        connect(m_plusBtn, &QPushButton::clicked, this, [this] { setDirection(1, true); });
        connect(m_revBtn, &QPushButton::clicked, this, [this] { toggleReverse(); });
    }
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        m_offsetCombo = new QComboBox(this);
        for (const OffsetPreset& p : kOffsets)
            m_offsetCombo->addItem(QLatin1String(p.label), p.hz);
        m_offsetCombo->addItem(QStringLiteral("Own"), -1.0);
        m_offsetCombo->setToolTip(QStringLiteral(
            "A standard offset, or Own: the value typed in the field."));
        tm.applyStyleSheet(m_offsetCombo, QStringLiteral("QComboBox { %1 }").arg(kFieldStyle));
        row->addWidget(m_offsetCombo, 1);
        m_offsetSpin = new QDoubleSpinBox(this);
        m_offsetSpin->setRange(0.0, 99'999.9);
        m_offsetSpin->setDecimals(1);
        m_offsetSpin->setSingleStep(5.0);
        m_offsetSpin->setSuffix(QStringLiteral(" kHz"));
        m_offsetSpin->setKeyboardTracking(false);
        m_offsetSpin->setFixedHeight(20);
        m_offsetSpin->setMinimumWidth(110);   // build 1233: "99999.9 kHz" and the arrows
        m_offsetSpin->setToolTip(QStringLiteral("The offset in kHz: type your own, or turn the wheel."));
        tm.applyStyleSheet(m_offsetSpin, kSpinStyle);   // build 1233
        row->addWidget(m_offsetSpin);
        outer->addLayout(row);
        connect(m_offsetCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
                &FmApplet::offsetPresetChosen);
        connect(m_offsetSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
                [this](double khz) { setOffsetHz(khz * 1e3, true); });
    }
    m_perBandCheck = new QCheckBox(QStringLiteral("Remember the offset for each band"), this);
    m_perBandCheck->setToolTip(QStringLiteral(
        "Each band (and each transverter's band) keeps its own direction and offset."));
    tm.applyStyleSheet(m_perBandCheck, kCheckStyle);
    outer->addWidget(m_perBandCheck);
    connect(m_perBandCheck, &QCheckBox::toggled, this, [this](bool on) {
        saveSettings();
        if (on)
            saveBandMemory();
    });

    m_readout = makeLabel(QString(), this, textStyle(QStringLiteral("color.text.primary"), true));
    m_readout->setWordWrap(true);
    outer->addWidget(m_readout);
    m_status = makeLabel(QString(), this, textStyle(QStringLiteral("color.text.label")));
    m_status->setWordWrap(true);
    outer->addWidget(m_status);
    outer->addStretch(1);
}

void FmApplet::loadSettings()
{
    m_loading = true;
    const anan::FmOptions o = anan::FmOptions::load();
    auto& st = AppSettings::instance();
    const bool narrow = o.deviationHz < 3750.0;
    m_dev5Btn->setChecked(!narrow);
    m_dev25Btn->setChecked(narrow);
    m_rxSqlBtn->setChecked(o.rxToneSql);
    selectTone(m_rxToneCombo, o.rxToneHz);
    m_notchCheck->setChecked(o.rxNotch);
    m_txCtcssBtn->setChecked(o.txCtcss);
    m_sameAsRxCheck->setChecked(st.value(QLatin1String(keys::kTxSameAsRx), QStringLiteral("True")).toString()
                                == QLatin1String("True"));
    selectTone(m_txToneCombo, st.value(QLatin1String(keys::kTxToneHz), 88.5).toDouble());
    m_tonePctSpin->setValue(static_cast<int>(std::lround(o.txTonePct)));
    m_1750MsSpin->setValue(std::clamp(st.value(QLatin1String(keys::kTone1750Ms), 1000).toInt(), 100, 5000));
    m_1750PctSpin->setValue(static_cast<int>(std::lround(o.tone1750Pct)));
    m_beepCheck->setChecked(st.value(QLatin1String(keys::kBeep), QStringLiteral("False")).toString()
                            == QLatin1String("True"));
    m_perBandCheck->setChecked(st.value(QLatin1String(keys::kRptPerBand), QStringLiteral("True")).toString()
                               == QLatin1String("True"));
    m_dir = o.rptDir;
    m_offsetHz = o.rptOffsetHz;
    {
        QSignalBlocker b(m_offsetSpin);
        m_offsetSpin->setValue(m_offsetHz / 1e3);
    }
    m_simplexBtn->setChecked(m_dir == 0);
    m_minusBtn->setChecked(m_dir < 0);
    m_plusBtn->setChecked(m_dir > 0);
    syncOffsetCombo();
    syncEnables();
    m_loading = false;
}

void FmApplet::saveSettings()
{
    if (m_loading)
        return;
    auto& st = AppSettings::instance();
    st.setValue(QLatin1String(keys::kDeviation), m_dev25Btn->isChecked() ? 2500.0 : 5000.0);
    st.setValue(QLatin1String(keys::kRxToneSql), tf(m_rxSqlBtn->isChecked()));
    st.setValue(QLatin1String(keys::kRxToneHz), m_rxToneCombo->currentData().toDouble());
    st.setValue(QLatin1String(keys::kRxNotch), tf(m_notchCheck->isChecked()));
    st.setValue(QLatin1String(keys::kTxCtcss), tf(m_txCtcssBtn->isChecked()));
    st.setValue(QLatin1String(keys::kTxSameAsRx), tf(m_sameAsRxCheck->isChecked()));
    st.setValue(QLatin1String(keys::kTxToneHz), m_txToneCombo->currentData().toDouble());
    st.setValue(QLatin1String(keys::kTxTonePct), static_cast<double>(m_tonePctSpin->value()));
    st.setValue(QLatin1String(keys::kTone1750Ms), m_1750MsSpin->value());
    st.setValue(QLatin1String(keys::kTone1750Pct), static_cast<double>(m_1750PctSpin->value()));
    st.setValue(QLatin1String(keys::kBeep), tf(m_beepCheck->isChecked()));
    st.setValue(QLatin1String(keys::kRptDir), m_dir);
    st.setValue(QLatin1String(keys::kRptOffsetHz), m_offsetHz);
    st.setValue(QLatin1String(keys::kRptPerBand), tf(m_perBandCheck->isChecked()));
    st.save();
    pushNow();
}

void FmApplet::pushNow(bool with1750)
{
    if (!m_model)
        return;
    QVariantMap m;
    if (with1750)
        m.insert(QStringLiteral("tone1750"), m_1750On);
    m_model->invokeBackendExtension(QStringLiteral("hl2"), QStringLiteral("anan.fm"), 0, m);
}

void FmApplet::syncEnables()
{
    m_txToneCombo->setEnabled(!m_sameAsRxCheck->isChecked());
    // Build 1232 (operator, 31.12: "I cannot type anything into the own
    // offset field, only a distorted bar at its start"): the offset list and
    // field were disabled in Simplex -- the default -- and a disabled field
    // had no style of its own (its text all but invisible). Both always work
    // now: the offset is set first, the direction when it is wanted.
    m_revBtn->setEnabled(m_dir != 0 || m_reverse);
}

void FmApplet::syncOffsetCombo()
{
    int idx = kOffsetCount;   // Own
    for (int i = 0; i < kOffsetCount; ++i) {
        if (std::fabs(kOffsets[i].hz - m_offsetHz) < 1.0) {
            idx = i;
            break;
        }
    }
    QSignalBlocker b(m_offsetCombo);
    m_offsetCombo->setCurrentIndex(idx);
}

void FmApplet::setDirection(int dir, bool fromUser)
{
    // A new direction ends REV: the receiver stays where it is now.
    if (fromUser && m_reverse) {
        m_reverse = false;
        m_revBtn->setChecked(false);
    }
    m_dir = std::clamp(dir, -1, 1);
    m_simplexBtn->setChecked(m_dir == 0);
    m_minusBtn->setChecked(m_dir < 0);
    m_plusBtn->setChecked(m_dir > 0);
    syncEnables();
    if (fromUser) {
        saveSettings();
        saveBandMemory();
    }
}

void FmApplet::setOffsetHz(double hz, bool fromUser)
{
    m_offsetHz = std::clamp(hz, 0.0, 99'999'900.0);
    {
        QSignalBlocker b(m_offsetSpin);
        m_offsetSpin->setValue(m_offsetHz / 1e3);
    }
    syncOffsetCombo();
    if (fromUser) {
        saveSettings();
        saveBandMemory();
    }
}

void FmApplet::offsetPresetChosen(int index)
{
    const double hz = m_offsetCombo->itemData(index).toDouble();
    if (hz < 0.0) {   // Own: the field keeps its value, and takes the focus
        m_offsetSpin->setFocus();
        m_offsetSpin->selectAll();
        return;
    }
    setOffsetHz(hz, true);
}

void FmApplet::toggleReverse()
{
    // REV: the receiver goes by the offset to the repeater's input, and the
    // direction turns round so that the transmitter goes to the output; the
    // same once more brings both back.
    if (m_dir == 0 || !m_retune) {
        m_revBtn->setChecked(m_reverse);
        return;
    }
    const double delta = m_dir * m_offsetHz;
    m_reverse = !m_reverse;
    m_revBtn->setChecked(m_reverse);
    m_dir = -m_dir;
    m_simplexBtn->setChecked(m_dir == 0);
    m_minusBtn->setChecked(m_dir < 0);
    m_plusBtn->setChecked(m_dir > 0);
    // The band memory keeps the repeater's own direction, not the reversed
    // one (saveBandMemory turns it back).
    auto& st = AppSettings::instance();
    st.setValue(QLatin1String(keys::kRptDir), m_dir);
    st.save();
    pushNow();
    m_retune(delta);
}

void FmApplet::saveBandMemory()
{
    if (m_loading || !m_perBandCheck->isChecked() || m_bandKey.isEmpty())
        return;
    const int dir = m_reverse ? -m_dir : m_dir;
    auto& st = AppSettings::instance();
    st.setValue(QLatin1String(keys::kRptBandPrefix) + m_bandKey,
                QStringLiteral("%1,%2").arg(dir).arg(m_offsetHz, 0, 'f', 0));
    st.save();
}

void FmApplet::loadBandMemory(const QString& band)
{
    const QString v = AppSettings::instance().value(QLatin1String(keys::kRptBandPrefix) + band).toString();
    const QStringList parts = v.split(QLatin1Char(','));
    if (parts.size() != 2)
        return;
    bool ok1 = false, ok2 = false;
    const int dir = parts.at(0).toInt(&ok1);
    const double hz = parts.at(1).toDouble(&ok2);
    if (!ok1 || !ok2)
        return;
    m_loading = true;
    setDirection(dir, false);
    setOffsetHz(hz, false);
    m_loading = false;
    saveSettings();
}

QString FmApplet::bandKeyFor(double hz)
{
    const double mhz = hz / 1e6;
    struct Band {
        double lo, hi;
        const char* key;
    };
    static constexpr Band kBands[] = {
        {1.7, 2.1, "160m"},     {3.4, 4.1, "80m"},       {5.2, 5.5, "60m"},
        {6.9, 7.4, "40m"},      {10.0, 10.2, "30m"},     {13.9, 14.4, "20m"},
        {18.0, 18.2, "17m"},    {20.9, 21.5, "15m"},     {24.8, 25.0, "12m"},
        {27.9, 29.8, "10m"},    {49.9, 54.1, "6m"},      {69.8, 71.6, "4m"},
        {143.9, 148.1, "2m"},   {218.9, 225.1, "1.25m"}, {419.9, 450.1, "70cm"},
        {901.9, 928.1, "33cm"}, {1239.9, 1300.1, "23cm"}, {2299.9, 2450.1, "13cm"},
        {3299.9, 3500.1, "9cm"}, {5649.9, 5925.1, "6cm"}, {10000.0, 10500.0, "3cm"},
    };
    for (const Band& b : kBands) {
        if (mhz >= b.lo && mhz <= b.hi)
            return QLatin1String(b.key);
    }
    if (hz <= 0.0)
        return {};
    return QStringLiteral("f%1").arg(static_cast<int>(mhz));   // anything else: its MHz
}

void FmApplet::setFeatureEnabled(bool on)
{
    // Build 1234: the Appearance check box took the applet away -- no scan,
    // no beep left running (the backend drops the FM options itself).
    m_featureOn = on;
    if (!on) {
        if (m_scanBtn->isChecked())
            m_scanBtn->setChecked(false);
        m_1750Timer->stop();
        end1750Now();
    }
    pushNow();
}

void FmApplet::setRadioModel(RadioModel* model)
{
    m_model = model;
    if (m_model)
        connect(&m_model->transmitModel(), &TransmitModel::transmittingChanged, this,
                &FmApplet::onTransmitting);
}

// Build 1235: the beep at the start of an FM transmission -- on at key-down
// for the length set, off at its end or at key-up, whichever comes first.
void FmApplet::onTransmitting(bool tx)
{
    if (!tx) {
        m_1750Timer->stop();
        end1750Now();
        return;
    }
    const auto& fs = anan::AnanFmState::instance();
    if (!m_featureOn || !m_beepCheck->isChecked() || !fs.fmMode.load(std::memory_order_relaxed)
        || !fs.connected.load(std::memory_order_relaxed) || m_1750On) {
        return;
    }
    m_1750On = true;
    m_1750Timer->start(m_1750MsSpin->value());
    pushNow(true);
}

void FmApplet::end1750Now()
{
    if (!m_1750On)
        return;
    m_1750On = false;
    pushNow(true);
}

void FmApplet::poll()
{
    auto& fs = anan::AnanFmState::instance();
    const bool connected = fs.connected.load(std::memory_order_relaxed);
    const bool fm = fs.fmMode.load(std::memory_order_relaxed);
    const double dial = fs.dialHz.load(std::memory_order_relaxed);
    const double tx = fs.txHz.load(std::memory_order_relaxed);
    const double off = fs.offsetHz.load(std::memory_order_relaxed);

    // A new band: its own offset (and REV is over -- the receiver was moved
    // by the band change).
    if (connected && dial > 0.0) {
        const QString band = bandKeyFor(m_reverse ? dial - (-m_dir) * m_offsetHz : dial);
        if (band != m_bandKey) {
            const bool first = m_bandKey.isEmpty();
            m_bandKey = band;
            if (!first && m_reverse) {
                m_reverse = false;
                m_revBtn->setChecked(false);
            }
            if (m_perBandCheck->isChecked())
                loadBandMemory(band);
            syncEnables();
        }
    }

    // The tone lamp.
    if (!m_rxSqlBtn->isChecked()) {
        m_rxLamp->setText(QString());
    } else if (!fm || !fs.toneValid.load(std::memory_order_relaxed)) {
        m_rxLamp->setText(fm ? QStringLiteral("waiting") : QStringLiteral("not FM"));
        styleOnce(m_rxLamp, textStyle(QStringLiteral("color.text.label"), true));
    } else if (fs.toneOpen.load(std::memory_order_relaxed)) {
        m_rxLamp->setText(QStringLiteral("TONE"));
        styleOnce(m_rxLamp, textStyle(QStringLiteral("color.accent.success"), true));
    } else {
        m_rxLamp->setText(QStringLiteral("no tone"));
        styleOnce(m_rxLamp, textStyle(QStringLiteral("color.text.label"), true));
    }
    // The scan.
    if (m_scanBtn->isChecked()) {
        const double heard = fm && fs.toneValid.load(std::memory_order_relaxed)
                                 ? fs.heardHz.load(std::memory_order_relaxed) : 0.0;
        if (heard > 0.0)
            m_heardHz = heard;   // kept after the station has gone
        m_heardLabel->setText(m_heardHz > 0.0
                                  ? QStringLiteral("Heard: %1 Hz").arg(m_heardHz, 0, 'f', 1)
                                  : (fm ? QStringLiteral("Listening...") : QStringLiteral("Not in FM")));
    } else if (m_heardHz <= 0.0) {
        m_heardLabel->setText(QStringLiteral("Tone not scanned"));
    }
    m_useBtn->setEnabled(m_heardHz > 0.0);

    // The frequencies and the verdict.
    if (!connected || dial <= 0.0) {
        m_readout->setText(QString());
        m_status->setText(QStringLiteral("No radio connected."));
        styleOnce(m_status, textStyle(QStringLiteral("color.text.label")));
        return;
    }
    QString rd = QStringLiteral("RX %1  TX %2 MHz").arg(fmtMhz(dial), fmtMhz(tx > 0.0 ? tx : dial));
    if (off != 0.0)
        rd += QStringLiteral("  (%1%2)").arg(off < 0.0 ? QStringLiteral("-") : QStringLiteral("+"), fmtOffset(off));
    if (m_reverse)
        rd += QStringLiteral("  REV");
    m_readout->setText(rd);
    const QString refusal = fs.refusal();
    if (!refusal.isEmpty()) {
        m_status->setText(refusal);
        styleOnce(m_status, textStyle(QStringLiteral("color.accent.danger"), true));
    } else if (!fm) {
        m_status->setText(QStringLiteral("The transmitting receiver is not in FM: the offset and the "
                                         "tones work in FM only."));
        styleOnce(m_status, textStyle(QStringLiteral("color.text.label")));
    } else if (fs.tone1750.load(std::memory_order_relaxed)) {
        m_status->setText(QStringLiteral("1750 Hz call beep on the air."));
        styleOnce(m_status, textStyle(QStringLiteral("color.accent.warning"), true));
    } else {
        m_status->setText(QString());
    }
}

} // namespace AetherSDR
