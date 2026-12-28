#include "VfoWidget.h"
#include "AudioButtonIcon.h"

#include <QList>
#include <QPair>
#include <QScopeGuard>
#include "ControlAvailabilityRegistry.h"
#include "AntennaChoiceGate.h"
#include "SplitAudioProfile.h"
#include "VfoDisplayDefaults.h"
#ifdef HAVE_CW_RX_BACKENDS
#include "models/CwDecodeSettings.h"
#endif
#include "ScopedChildWidget.h"
#include "AgcModeAvailability.h"
#include "FmTonePresentation.h"
#include "gui/CtcssToneLabel.h"
#include "PhaseKnob.h"
#include "ModeFilterPresets.h"
#include "VoiceModeGate.h"   // isCwMode() — one CW-mode list, not thirteen
#include "SmartMtrWidget.h"
#include "MeterViewController.h"
#include "DisplaySettings.h"
#include "AdaptiveFilterControls.h"
#include "ComboStyle.h"
#include "FrequencyEntryParser.h"
#include "GuardedSlider.h"
#include "RxApplet.h"
#include "SliceColorManager.h"
#include "SliceLabel.h"
#include "core/DigitalVoiceFeature.h"
#include "core/KiwiSdrProtocol.h"
#include "models/RadioModel.h"
#include "gui/AnanRatedPower.h"   // build 578
#include "core/backends/anan/AnanUiState.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "Theme.h"
#include "ButtonStyles.h"
#include "core/AppSettings.h"
#include "core/FineWheel.h"   // build 1181
#include "InteractionSettings.h"

#include <QDateTime>
#include <QAction>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QPointer>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QTimer>
#include <QFontMetricsF>
#include <QLabel>
#include <QSlider>
#include <QAccessible>
#include <QAccessibleWidget>
#include <QLineEdit>
#include <QComboBox>
#include <QCheckBox>
#include <QFrame>
#include <QListView>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QMenu>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFontMetrics>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QVariant>
#include <QDir>
#include <QFile>
#include <QPixmap>
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include "core/SsbSideband.h"   // build 353: SSB entry of the mode-button menu
#include <QApplication>   // build 340
#include <QWindow>
#include <QImage>            // FlagShadow::m_shadowImage (was transitive only)
#include <QtMath>            // qCeil in FlagShadow::paintEvent
#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>
#include "core/ThemeManager.h"
#include "FreqLineEdit.h"

// QSlider that always accepts wheel events, preventing propagation to parent
// (e.g. SpectrumWidget frequency scroll) at min/max boundaries. (#547 BUG-002)
// GuardedSlider moved to GuardedSlider.h for use across all applets (#570)

// Horizontal level meter bar: maps a dBm value to a filled bar.
// Range: -130 (empty) to -20 dBm (full). Color: cyan with green tint above S9.
class LevelBar : public QWidget {
public:
    explicit LevelBar(const float& valueRef, QWidget* parent = nullptr)
        : QWidget(parent), m_value(valueRef) {}
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, false);
        // Background
        p.fillRect(rect(), QColor(0x10, 0x10, 0x1c));
        // Border
        p.setPen(QColor(0x30, 0x40, 0x50));
        p.drawRect(rect().adjusted(0, 0, -1, -1));
        // Fill: map -130...-20 dBm to 0...1
        constexpr float lo = -130.0f, hi = -20.0f;
        float frac = std::clamp((m_value - lo) / (hi - lo), 0.0f, 1.0f);
        int fillW = static_cast<int>(frac * (width() - 2));
        if (fillW > 0) {
            // Cyan below S9 (-73 dBm), green above
            QColor color = (m_value < -73.0f) ? QColor(0x00, 0xb4, 0xd8)
                                               : QColor(0x00, 0xd8, 0x60);
            p.fillRect(1, 1, fillW, height() - 2, color);
        }
    }
private:
    const float& m_value;
};

// Slider that resets to a default value on double-click.
// Extends GuardedSlider for controls-lock support (#745).
class ResetSlider : public GuardedSlider {
public:
    explicit ResetSlider(int resetVal, Qt::Orientation o, QWidget* parent = nullptr)
        : GuardedSlider(o, parent), m_resetVal(resetVal) {}
protected:
    void mouseDoubleClickEvent(QMouseEvent*) override { setValue(m_resetVal); }
private:
    int m_resetVal;
};

// ResetSlider filled from the centre outward with a centre-mark dot, for pan /
// balance controls. Over-paints the stylesheet's (0 -> handle) sub-page with
// groove colour, then fills (centre -> handle) in accent, clipped around the
// handle disc.
class CenterMarkSlider : public ResetSlider {
public:
    explicit CenterMarkSlider(int resetVal, Qt::Orientation o, QWidget* parent = nullptr)
        : ResetSlider(resetVal, o, parent) {}
protected:
    void paintEvent(QPaintEvent* ev) override {
        ResetSlider::paintEvent(ev);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);

        auto& tm = AetherSDR::ThemeManager::instance();
        const int cx = width() / 2;
        const int cy = height() / 2;
        const int grooveY = cy - 2;

        QStyleOptionSlider opt;
        initStyleOption(&opt);
        const QRect handleRect = style()->subControlRect(
            QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);
        const int handleCx = handleRect.center().x();

        QPainterPath clip;
        clip.addRect(rect());
        QPainterPath handlePath;
        handlePath.addEllipse(handleRect.adjusted(-1, -1, 1, 1));
        p.setClipPath(clip.subtracted(handlePath));

        p.setPen(Qt::NoPen);
        if (handleCx < cx) {
            p.setBrush(tm.color("color.background.1"));
            p.drawRect(QRect(0, grooveY, handleCx, 4));
            p.setBrush(tm.color("color.accent"));
            p.drawRect(QRect(handleCx, grooveY, cx - handleCx, 4));
        } else {
            p.setBrush(tm.color("color.background.1"));
            p.drawRect(QRect(0, grooveY, cx, 4));
        }

        p.setBrush(QColor("#608090"));
        p.drawEllipse(QPointF(cx, cy), 2.5, 2.5);
    }
};

// Button that paints a solid left- or right-pointing triangle.
class TriBtn : public QPushButton {
public:
    enum Dir { Left, Right };
    explicit TriBtn(Dir dir, QWidget* parent = nullptr)
        : QPushButton(parent), m_dir(dir)
    {
        setFlat(false);
        setFixedSize(22, 22);
        AetherSDR::ThemeManager::instance().applyStyleSheet(this, "QPushButton { background: {{color.background.1}}; border: 1px solid {{color.background.1}}; "
            "border-radius: 3px; padding: 0; margin: 0; min-width: 0; min-height: 0; }"
            "QPushButton:hover { background: {{color.background.1}}; }"
            "QPushButton:pressed { background: {{color.accent}}; }");
    }
protected:
    void paintEvent(QPaintEvent* ev) override {
        QPushButton::paintEvent(ev);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0xc8, 0xd8, 0xe8));
        const double cx = width() / 2.0, cy = height() / 2.0;
        if (m_dir == Left) {
            const QPointF tri[] = {{cx + 3.0, cy - 4.0}, {cx + 3.0, cy + 4.0}, {cx - 3.0, cy}};
            p.drawPolygon(tri, 3);
        } else {
            const QPointF tri[] = {{cx - 3.0, cy - 4.0}, {cx - 3.0, cy + 4.0}, {cx + 3.0, cy}};
            p.drawPolygon(tri, 3);
        }
    }
private:
    Dir m_dir;
};

// QStackedWidget::sizeHint() returns the max of all pages, not the current page.
// When DSP tab is taller than Mode tab (digContainer visible in DIGU/DIGL), this
// causes VfoWidget to over-allocate height and produce a gap inside the Mode tab.
// Override sizeHint/minimumSizeHint to report only the current page's preferred size.
class TabStack : public QStackedWidget {
public:
    using QStackedWidget::QStackedWidget;
    QSize sizeHint() const override {
        const QWidget* w = currentWidget();
        return w ? w->sizeHint() : QStackedWidget::sizeHint();
    }
    QSize minimumSizeHint() const override {
        const QWidget* w = currentWidget();
        return w ? w->minimumSizeHint() : QStackedWidget::minimumSizeHint();
    }
    // Forward height-for-width from the current page so a page that keeps an
    // aspect ratio (e.g. SmartMtrWidget) drives the strip height; pages without
    // it (the S-meter spacer) are unaffected.
    bool hasHeightForWidth() const override {
        const QWidget* w = currentWidget();
        return w ? w->hasHeightForWidth() : QStackedWidget::hasHeightForWidth();
    }
    int heightForWidth(int width) const override {
        const QWidget* w = currentWidget();
        return (w && w->hasHeightForWidth()) ? w->heightForWidth(width)
                                             : QStackedWidget::heightForWidth(width);
    }
};

// Lightweight sibling surface for the VFO flag's elevation shadow. Keeping the
// shadow separate from VfoWidget means live meter repaints do not re-blur the
// entire flag at animation rate.
class FlagShadow : public QWidget {
public:
    explicit FlagShadow(QWidget* parent)
        : QWidget(parent)
    {
        setObjectName(QStringLiteral("VfoFlagShadow"));
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_TranslucentBackground);
        setAutoFillBackground(false);
    }

    void setFlagGeometry(const QRect& flagGeometry)
    {
        setGeometry(flagGeometry.adjusted(
            -kHorizontalMargin, -kTopMargin,
            kHorizontalMargin, kBottomMargin));
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const qreal dpr = devicePixelRatioF();
        const QSize pixelSize(
            qMax(1, qCeil(width() * dpr)),
            qMax(1, qCeil(height() * dpr)));
        if (m_shadowImage.size() != pixelSize
            || !qFuzzyCompare(m_shadowImage.devicePixelRatio(), dpr)) {
            rebuildShadow(pixelSize, dpr);
        }

        QPainter p(this);
        p.drawImage(QPoint(0, 0), m_shadowImage);
    }

private:
    static void boxBlurPass(const std::vector<quint8>& source,
                            std::vector<quint8>& target,
                            int width,
                            int height,
                            int radius,
                            bool horizontal)
    {
        const int window = 2 * radius + 1;
        if (horizontal) {
            for (int y = 0; y < height; ++y) {
                int sum = 0;
                for (int x = 0; x <= radius && x < width; ++x) {
                    sum += source[static_cast<size_t>(y * width + x)];
                }
                for (int x = 0; x < width; ++x) {
                    target[static_cast<size_t>(y * width + x)] =
                        static_cast<quint8>(sum / window);
                    const int removeX = x - radius;
                    const int addX = x + radius + 1;
                    if (removeX >= 0) {
                        sum -= source[static_cast<size_t>(y * width + removeX)];
                    }
                    if (addX < width) {
                        sum += source[static_cast<size_t>(y * width + addX)];
                    }
                }
            }
            return;
        }

        for (int x = 0; x < width; ++x) {
            int sum = 0;
            for (int y = 0; y <= radius && y < height; ++y) {
                sum += source[static_cast<size_t>(y * width + x)];
            }
            for (int y = 0; y < height; ++y) {
                target[static_cast<size_t>(y * width + x)] =
                    static_cast<quint8>(sum / window);
                const int removeY = y - radius;
                const int addY = y + radius + 1;
                if (removeY >= 0) {
                    sum -= source[static_cast<size_t>(removeY * width + x)];
                }
                if (addY < height) {
                    sum += source[static_cast<size_t>(addY * width + x)];
                }
            }
        }
    }

    void rebuildShadow(const QSize& pixelSize, qreal dpr)
    {
        QImage mask(pixelSize, QImage::Format_ARGB32_Premultiplied);
        mask.fill(Qt::transparent);
        {
            QPainter p(&mask);
            p.scale(dpr, dpr);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0, 0, 0, kShadowAlpha));
            const QRectF flagRect(
                kHorizontalMargin,
                kTopMargin,
                width() - 2 * kHorizontalMargin,
                height() - kTopMargin - kBottomMargin);
            p.drawRoundedRect(
                flagRect.translated(0.0, kOffsetY).adjusted(1.0, 1.0, -1.0, -1.0),
                4.0,
                4.0);
        }

        const int pixelCount = pixelSize.width() * pixelSize.height();
        // Reused across rebuilds: resize() keeps prior capacity, so a resize
        // (tab open/close, collapse toggle) doesn't malloc/free tens of KB each
        // time. Every element is overwritten below before it is read.
        m_alpha.resize(static_cast<size_t>(pixelCount));
        m_scratch.resize(static_cast<size_t>(pixelCount));
        std::vector<quint8>& alpha = m_alpha;
        std::vector<quint8>& scratch = m_scratch;
        for (int y = 0; y < pixelSize.height(); ++y) {
            const QRgb* row = reinterpret_cast<const QRgb*>(mask.constScanLine(y));
            for (int x = 0; x < pixelSize.width(); ++x) {
                alpha[static_cast<size_t>(y * pixelSize.width() + x)] =
                    static_cast<quint8>(qAlpha(row[x]));
            }
        }

        const int radius = qMax(1, qRound(kBoxBlurRadius * dpr));
        for (int pass = 0; pass < 3; ++pass) {
            boxBlurPass(
                alpha, scratch, pixelSize.width(), pixelSize.height(), radius, true);
            boxBlurPass(
                scratch, alpha, pixelSize.width(), pixelSize.height(), radius, false);
        }

        m_shadowImage = QImage(pixelSize, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < pixelSize.height(); ++y) {
            QRgb* row = reinterpret_cast<QRgb*>(m_shadowImage.scanLine(y));
            for (int x = 0; x < pixelSize.width(); ++x) {
                const quint8 a =
                    alpha[static_cast<size_t>(y * pixelSize.width() + x)];
                row[x] = qRgba(0, 0, 0, a);
            }
        }
        m_shadowImage.setDevicePixelRatio(dpr);
    }

    static constexpr int kHorizontalMargin = 28;
    static constexpr int kTopMargin = 24;
    static constexpr int kBottomMargin = 38;
    static constexpr qreal kBoxBlurRadius = 8.0;
    static constexpr qreal kOffsetY = 10.0;
    static constexpr int kShadowAlpha = 150;

    QImage m_shadowImage;
    std::vector<quint8> m_alpha;    // reused blur scratch (see rebuildShadow)
    std::vector<quint8> m_scratch;
};

namespace AetherSDR {

static bool isFmRfMode(const QString& mode)
{
    return mode == "FM" || mode == "NFM" || mode == "DFM"
        || mode == "DSTR";
}

static bool hasFmToneControls(const QString& mode)
{
    return mode == "FM" || mode == "NFM" || mode == "DFM";
}

// ── Styles ────────────────────────────────────────────────────────────────────

// Background is painted manually in paintEvent for true alpha transparency.
static const QString kBgStyle =
    "QWidget#VfoWidgetRoot { background: transparent; border: none; }";

// kFlatBtn: moved to the button-style catalogue (ButtonStyles.cpp), "vfo.ant.rx" / "vfo.ant.tx" -- build 773.

// ANAN fork, build 448 (operator, 16.11: new users did not take the speaker,
// DSP, mode and X/RIT tabs for buttons -- #6888a0 looked like disabled
// buttons): the tabs are light, brighten and underline under the mouse.
// Build 548 (operator, 20.11: "over the spectrum -- draw it as it was drawn
// there before, the same transparency, only 25 % lighter"). The collapsed
// flag's SmartMTR numbers, drawn as the spectrum overlay drew them under the
// flag until build 545: no plate, light 11 px text with a black one-pixel
// halo. Build 556: one opacity for the whole text (see paintEvent).
class OutlinedValueLabel : public QLabel
{
public:
    explicit OutlinedValueLabel(QWidget* parent) : QLabel(parent)
    {
        QFont f = font();
        f.setPixelSize(11);
        f.setWeight(QFont::Light);
        setFont(f);
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    void setValueOpacity(double o)
    {
        if (qAbs(o - m_opacity) < 0.04)
            return;
        m_opacity = o;
        update();
    }
    QSize sizeHint() const override
    {
        const QFontMetricsF fm(font());
        return QSize(int(std::ceil(fm.horizontalAdvance(text()))) + 3,
                     int(std::ceil(fm.height())) + 2);
    }
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setFont(font());
        const QFontMetricsF fm(font());
        const double lineH = fm.height();
        // Build 556 (operator, 20.11: "the digits are brighter than the
        // letters -- the same colour for the digits"): the whole text at the
        // units' opacity (the old 0.55, x 1.25).
        const double op = qMin(1.0, m_opacity * 0.55 * 1.25);
        const QString t = text();
        if (!t.isEmpty()) {
            const QRectF r(1.0, 1.0, fm.horizontalAdvance(t) + 1.0, lineH);
            QColor black(0, 0, 0);
            black.setAlphaF(op);
            p.setPen(black);
            static const int kOff[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
            for (const auto& o : kOff)
                p.drawText(r.translated(o[0], o[1]), Qt::AlignVCenter | Qt::AlignLeft, t);
            QColor white = SmartMtrColors::kIndicator;
            white.setAlphaF(white.alphaF() * op);
            p.setPen(white);
            p.drawText(r, Qt::AlignVCenter | Qt::AlignLeft, t);
        }
    }

private:
    double m_opacity{1.0};
};

// ANAN fork build 676 (operator, 24.11: "on the expanded flag the upper line
// must be centred over the lower one"). QLabel centres its lines through
// QTextLayout, which gives a line wider than the label no centring offset
// (it starts at the left edge) while the shorter line is centred in the
// label -- so once the gap left of the frequency (build 556's width limit)
// is narrower than "SWR 2.0:1", the two lines no longer share a centre.
// This label centres every line on its own middle, also a line wider than
// it (that one is clipped evenly on both sides).
class CenteredLinesLabel : public QLabel
{
public:
    using QLabel::QLabel;
    // Build 714: a strip at the right that stays empty -- the gap to the
    // frequency field, inside the label so the row's spacing does not add.
    void setRightPad(int px) { m_rightPad = std::max(0, px); update(); }
    int rightPad() const { return m_rightPad; }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const QString t = text();
        if (t.isEmpty())
            return;
        QPainter p(this);
        p.setFont(font());
        p.setPen(palette().color(QPalette::WindowText));
        const QFontMetricsF fm(font());
        const QStringList lines = t.split(QLatin1Char('\n'));
        const double lineH = fm.lineSpacing();
        double y = (height() - lineH * lines.size()) / 2.0 + fm.ascent();
        const double area = std::max(0, width() - m_rightPad);
        for (const QString& line : lines) {
            p.drawText(QPointF((area - fm.horizontalAdvance(line)) / 2.0, y), line);
            y += lineH;
        }
    }

private:
    int m_rightPad{0};
};

static const char* kTabLblColor = "#c8d8e8";
// Build 462 (operator, 16.11: "the tab texts are brighter than the speaker
// and the frequency digits -- bring them to the speaker's colour"): all three
// are #c8d8e8, but the bold 13 px text has far more ink than the speaker's
// thin strokes. Measured on the operator's screenshot, the mean luminance of
// the drawn pixels: speaker 138, DSP / LSB / X/RIT 163 - 171 (0.82 of it).
// The texts take #c8d8e8 x 0.84: #a8b5c3. The speaker keeps kTabLblColor.
// kTabLblNormal: moved to the button-style catalogue (ButtonStyles.cpp), "vfo.tab" -- build 773.

// kTabLblActive: moved to the button-style catalogue (ButtonStyles.cpp), "vfo.tab.active" -- build 773.

// kTabLblDspActive: moved to the button-style catalogue (ButtonStyles.cpp), "vfo.tab.dsp" -- build 773.

// kDisabledBtn: moved to the button-style catalogue (ButtonStyles.cpp), the :disabled rule of "vfo.dsp.caption" / "vfo.sql.*" -- build 773.

// kDspToggle: moved to the button-style catalogue (ButtonStyles.cpp), "vfo.dsp" -- build 773.

// Active-accent variant for the non-checkable ADSP launcher: mirrors the
// green "active" look the radio-side toggles get via :checked, so a client-side
// NR module being on (NR2 / NR4 / MNR / BNR / DFNR / RN2) is visible on the VFO
// grid without opening the AetherDSP applet. (#3800)
// kDspToggleActive: moved to the button-style catalogue (ButtonStyles.cpp), "vfo.dsp.active" -- build 773.

// kModeBtn: moved to the button-style catalogue (ButtonStyles.cpp), "vfo.mode" -- build 773.

// Shared :disabled rule: a stylesheet colour beats the disabled palette, so
// a label in a disabled row stays bright unless the sheet says otherwise.
// #5e6e7c is ~0.45 of makeOptLabel()'s #c8d8e8 over the flag background (a
// lighter step, ~0.65, from kLabelStyle's #8aa8c0). Used by kLabelStyle and
// by makeOptLabel() below. Note the rule only bites a label whose row is
// disabled as a container: today that is the APF level row while APF is off
// (#4658); rows that disable just their slider (SQL) keep a bright label.
static const QString kDisabledLabelRule =
    "QLabel:disabled { color: #5e6e7c; }";

static const QString kLabelStyle =
    "QLabel { background: transparent; border: none; color: #8aa8c0; font-size: 13px; }"
    + kDisabledLabelRule;

// Meter-view selector buttons.  Unselected look matches the DSP NR/NB/ANF
// toggles exactly (kDspToggle base + hover); the selected/checked look matches
// an enabled filter preset exactly (kModeBtn's blue checked rule).
// kMeterOptBtn: moved to the button-style catalogue (ButtonStyles.cpp), "vfo.meter" -- build 773.

static bool likelyTxAntennaFallbackToken(const QString& token)
{
    const QString upper = token.toUpper();
    if (upper.startsWith(QStringLiteral("RX")))
        return false;
    return upper.startsWith(QStringLiteral("ANT"))
        || upper.startsWith(QStringLiteral("TX"))
        || upper == QStringLiteral("XVTR");
}

// ── Accessibility ─────────────────────────────────────────────────────────────
// The VFO flag custom-paints its chrome and, while collapsed, the slice-letter
// and TX badges (the expanded controls are accessible child widgets). Expose a
// Grouping with a live summary so the flag isn't opaque to AT tools — especially
// collapsed, where the badges have no widget equivalent. (#3754)

// Object name tagged on the ESC level-meter bars so the factory can recognise
// them without LevelBar needing its own metaobject (it has no Q_OBJECT).
static const char* const kLevelBarObjectName = "AetherSDR.LevelBar";

// LevelBar is a render-only meter for the ESC combiner output; like PhaseKnob,
// the named ESC gain/phase sliders are the accessible interface, so the bar
// itself is decorative and returns NoRole to drop out of AT navigation.
class LevelBarAccessible : public QAccessibleWidget {
public:
    explicit LevelBarAccessible(QWidget* w) : QAccessibleWidget(w) {}
    QAccessible::Role role() const override { return QAccessible::NoRole; }
};

class VfoWidgetAccessible : public QAccessibleWidget {
public:
    explicit VfoWidgetAccessible(QWidget* w)
        : QAccessibleWidget(w, QAccessible::Grouping) {}
    QString text(QAccessible::Text t) const override
    {
        if (t == QAccessible::Name) {
            if (auto* vfo = qobject_cast<VfoWidget*>(widget()))
                return vfo->accessibleSummary();
        }
        return QAccessibleWidget::text(t);
    }
};

static QAccessibleInterface* vfoAccessibleFactory(const QString& key, QObject* obj)
{
    if (key == QLatin1String("AetherSDR::VfoWidget"))
        return new VfoWidgetAccessible(qobject_cast<QWidget*>(obj));
    if (auto* w = qobject_cast<QWidget*>(obj);
        w && w->objectName() == QLatin1String(kLevelBarObjectName))
        return new LevelBarAccessible(w);
    return nullptr;
}

QString VfoWidget::accessibleSummary() const
{
    if (!m_slice)
        return QStringLiteral("VFO flag");
    const QString letter = m_slice->letter();
    QString s = letter.isEmpty() ? QStringLiteral("VFO")
                                 : QStringLiteral("VFO slice %1").arg(letter);
    s += QStringLiteral(", %1 MHz").arg(m_slice->frequency(), 0, 'f', 6);
    if (!m_slice->inCapture())
        s += QStringLiteral(", out of capture; receive audio and decoders inactive");
    if (m_slice->isTxSlice())
        s += QStringLiteral(", transmit slice");
    if (m_collapsed)
        s += QStringLiteral(", collapsed");
    return s;
}

// ── Construction ──────────────────────────────────────────────────────────────

VfoWidget::VfoWidget(QWidget* parent)
    : QWidget(parent)
{
    qApp->installEventFilter(this);   // build 340: foldOnOutsidePress
    static bool s_a11yFactoryInstalled = false;
    if (!s_a11yFactoryInstalled) {
        s_a11yFactoryInstalled = true;
        QAccessible::installFactory(vfoAccessibleFactory);
    }
    // Container scope — VFO flags are their own theming surface; inspector
    // clicks should land here, not bubble up to `spectrum`.  Lives under
    // the spectrum scope so unset tokens inherit the spectrum overrides.
    AetherSDR::theme::setContainer(this, QStringLiteral("spectrum/vfo"));
    // ANAN-100D port (operator, 04.11): the flag shows the plain arrow,
    // like the applet panel -- not the panadapter's crosshair it would
    // inherit, nor a hand over its controls.
    setCursor(Qt::ArrowCursor);

    setObjectName("VfoWidgetRoot");
    setMinimumWidth(WIDGET_W);
    setMaximumWidth(WIDGET_W);
    setAttribute(Qt::WA_TransparentForMouseEvents, false);
    setAttribute(Qt::WA_TranslucentBackground);
    setAutoFillBackground(false);
    setStyleSheet(kBgStyle);
    setMouseTracking(true);   // build 250: hover over the flag is the flag's

    m_signalMeterFraction = signalDbmToMeterFraction(m_signalDbm);
    m_targetSignalMeterFraction = m_signalMeterFraction;
    m_signalMeterAnimation.setTimerType(Qt::PreciseTimer);
    m_signalMeterAnimation.setInterval(kSignalMeterAnimationIntervalMs);
    connect(&m_signalMeterAnimation, &QTimer::timeout, this, &VfoWidget::animateSignalMeter);

    m_accessibleFrequencyTimer.setSingleShot(true);
    connect(&m_accessibleFrequencyTimer, &QTimer::timeout, this, [this]() {
        if (!QAccessible::isActive()) return;
        if (m_pendingAccessibleFrequencyText == m_lastAccessibleFrequencyText) return;
        m_lastAccessibleFrequencyText = m_pendingAccessibleFrequencyText;
        QAccessibleValueChangeEvent event(m_freqLabel, m_pendingAccessibleFrequencyText);
        QAccessible::updateAccessibility(&event);
    });

    buildUI();

    // Meter view (standard S-Meter vs SmartMTR) is a global, live-updating
    // choice owned by MeterViewController.  Apply the current value, then track
    // changes so a toggle on any flag updates this one too.  Restores the
    // persisted choice for flags opened later or after an app restart.
    applyMeterView(MeterViewController::instance().smartMtr());
    connect(&MeterViewController::instance(), &MeterViewController::changed,
            this, &VfoWidget::applyMeterView);
    // Extremes options are also global + live: re-push to this flag's SmartMTR
    // widget whenever any flag changes them.
    connect(&MeterViewController::instance(), &MeterViewController::extremesChanged,
            this, &VfoWidget::pushSmartMtrOptions);
    // The TX-meter choice swaps the SmartMTR input (signal <-> mic) rather than
    // its options, so re-push the input when it changes on any flag.
    connect(&MeterViewController::instance(), &MeterViewController::txMeterChanged,
            this, &VfoWidget::pushSmartMtrInput);
    // The pushes above update this flag's rendering; also re-seed its option
    // CONTROLS so a change made on another open flag's selector doesn't leave
    // this flag's checkbox/combos showing a stale value.
    connect(&MeterViewController::instance(), &MeterViewController::extremesChanged,
            this, &VfoWidget::syncSmartMtrSettingsControls);
    connect(&MeterViewController::instance(), &MeterViewController::txMeterChanged,
            this, &VfoWidget::syncSmartMtrSettingsControls);
    pushSmartMtrOptions(); // apply the persisted options to this new flag

    connect(&SliceColorManager::instance(), &SliceColorManager::colorsChanged,
            this, [this]() {
        syncFromSlice();  // refreshes badge stylesheet
        update();         // refreshes collapsed-mode painter
    });

    // Inspector coverage — VfoWidget paints its background + signal meter
    // through raw QPainter calls keyed off ThemeManager::color(), so
    // applyStyleSheet's reverse-map never sees it.  Declare every token
    // the widget reads so an Inspect-mode click on the flag, callsign
    // badge, or signal meter strip surfaces a meaningful hit-list.
    AetherSDR::ThemeManager::instance().declareWidgetTokens(this, QStringList{
        "color.background.0", "color.background.1", "color.background.2",
        "color.text.primary", "color.text.label",
        "color.accent", "color.accent.bright", "color.accent.dim",
        "color.accent.danger",
        "color.slice.a", "color.slice.b", "color.slice.c", "color.slice.d",
        "color.slice.e", "color.slice.f", "color.slice.g", "color.slice.h",
        "color.slice.tx",
    });
}

void VfoWidget::wheelEvent(QWheelEvent* ev)
{
    // Filter momentum (inertial) scrolling on macOS — these arrive after the
    // physical gesture ends and would generate unwanted tune commands.
    if (ev->phase() == Qt::ScrollMomentum) { ev->accept(); return; }

    // Determine whether we should handle this event at all.
    bool shouldTune = false;
    if (m_collapsed && m_slice) {
        // In collapsed mode, scroll anywhere to tune by step size
        shouldTune = true;
    } else if (m_freqStack && m_slice) {
        // Scroll over the frequency display tunes by step size.
        QPoint local = m_freqStack->mapFrom(this, ev->position().toPoint());
        shouldTune = m_freqStack->rect().contains(local);
    }

    if (!shouldTune) { ev->accept(); return; }
    if (m_slice->isLocked()) {
        m_slice->notifyTuneBlockedByLock();
        ev->accept();
        return;
    }

    // ANAN port (operator, 09.11): over the expanded frequency display the
    // wheel tunes the digit under the cursor -- 1 Hz over the last digit, 1 kHz
    // over the fourth from the right, 1 MHz over the seventh -- instead of by
    // the slice step, the panadapter moving with it (digitTuneRequested).
    // Collapsed, the whole widget keeps tuning by the step.
    long long digitStepHz = 0;
    if (!m_collapsed && m_freqLabel && m_freqStack->currentIndex() == 0) {
        const int place = freqDigitPlaceAt(m_freqLabel->mapFrom(this, ev->position().toPoint()));
        if (place >= 0) {
            digitStepHz = 1;
            for (int i = 0; i < place; ++i)
                digitStepHz *= 10;
        }
    }

    int stepHz = m_slice->stepHz();
    if (digitStepHz == 0 && stepHz <= 0) { ev->accept(); return; }

    // Compute steps from scroll delta — same logic as SpectrumWidget.
    int steps = 0;
    if (!ev->pixelDelta().isNull()) {
        // Trackpad / high-resolution scroll: accumulate pixel delta, 1 step per ~15px.
        if (qAbs(ev->pixelDelta().x()) > qAbs(ev->pixelDelta().y())) {
            ev->ignore(); return;
        }
        m_scrollAccum += ev->pixelDelta().y();
        steps = m_scrollAccum / 15;
        m_scrollAccum -= steps * 15;
        steps = qBound(-1, steps, 1);
    } else {
        // Standard mouse wheel: angleDelta in 1/8° units, one notch = 120.
        // ANAN fork build 1181: Shift+wheel as a horizontal delta (some
        // mice / drivers) -- the wheel of the fine step.
        int angleY = ev->angleDelta().y();
        if (angleY == 0 && (ev->modifiers() & Qt::ShiftModifier))
            angleY = ev->angleDelta().x();
        m_angleAccum += angleY;
        steps = m_angleAccum / 120;
        m_angleAccum -= steps * 120;
        steps = qBound(-1, steps, 1);
    }

    // Debounce: ignore steps arriving within 50ms of the last accepted step.
    if (steps != 0) {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now - m_lastWheelMs < 50) {
            steps = 0;
        } else {
            m_lastWheelMs = now;
        }
    }

    if (steps != 0) {
        if (reverseMouseWheel()) steps = -steps;  // #3302
        if (digitStepHz > 0) {
            const long long hz = std::llround(m_slice->frequency() * 1e6);
            const long long newHz = hz + steps * digitStepHz;
            // The panadapter scrolls under a filter that stays where it is,
            // so the digit being turned does not run away from the cursor.
            if (newHz > 0)
                emit digitTuneRequested(static_cast<double>(newHz) / 1e6);
        } else {
            // Build 1181: a tenth of the step while the fine-wheel modifier
            // (Keyboard Shortcuts window) is held; the digits as before.
            const int wheelStepHz = fineWheelHeld(ev->modifiers()) ? fineWheelStepHz(stepHz) : stepHz;
            double newMhz = m_slice->frequency() + steps * wheelStepHz / 1e6;
            emit stepTuneRequested(newMhz);
        }
    }
    ev->accept();
}

int VfoWidget::freqDigitPlaceAt(const QPoint& labelPos) const
{
    if (!m_freqLabel)
        return -1;
    const QString text = m_freqLabel->text();
    if (text.isEmpty() || !text.front().isDigit())
        return -1;   // "LOCKED"
    int digits = 0;
    for (const QChar c : text)
        if (c.isDigit())
            ++digits;
    // The label is right-aligned in its contents rect, so the text ends at
    // the rect's right edge.
    // ANAN fork build 664 (operator, 23.11: "tuning digit by digit with the
    // wheel on the flag changes not the digit under the mouse but the one
    // next to it"). OUR ERROR (build 9.11): the text does NOT end at the
    // contents rect's edge. QLabel (qlabel.cpp, paintEvent) first takes its
    // margin off the contents rect, and a label with a frame -- the style
    // sheet's 1 px border makes one -- and no indent set is indented by half
    // an 'x' less the margin on its aligned side: the text ends about half a
    // digit left of where this assumed, so over the right half of a digit
    // the wheel turned the digit to its right. The same rect as QLabel's.
    const QFontMetricsF fm(m_freqLabel->font());
    QRect cr = m_freqLabel->contentsRect();
    const int margin = m_freqLabel->margin();
    cr.adjust(margin, margin, -margin, -margin);
    int indent = m_freqLabel->indent();
    if (indent < 0 && m_freqLabel->frameWidth() > 0)
        indent = m_freqLabel->fontMetrics().horizontalAdvance(QLatin1Char('x')) / 2 - margin;
    if (indent > 0)
        cr.setRight(cr.right() - indent);
    double x = cr.right() + 1 - fm.horizontalAdvance(text);
    if (labelPos.x() < x)
        return digits - 1;   // left of the number: its leading digit
    int seen = 0;
    for (const QChar c : text) {
        const double adv = fm.horizontalAdvance(c);
        if (c.isDigit())
            ++seen;
        if (labelPos.x() < x + adv) {
            // Over a separator: the digit right after it.
            return c.isDigit() ? digits - seen : std::max(0, digits - seen - 1);
        }
        x += adv;
    }
    return 0;   // right of the number: the units
}

// Build 872: the box of the digit at `place` (0 = Hz units), laid out as
// freqDigitPlaceAt() reads it; empty when there is none.
QRectF VfoWidget::freqDigitRect(int place) const
{
    if (!m_freqLabel || place < 0)
        return {};
    const QString text = m_freqLabel->text();
    if (text.isEmpty() || !text.front().isDigit())
        return {};
    int digits = 0;
    for (const QChar c : text)
        if (c.isDigit())
            ++digits;
    const QFontMetricsF fm(m_freqLabel->font());
    QRect cr = m_freqLabel->contentsRect();
    const int margin = m_freqLabel->margin();
    cr.adjust(margin, margin, -margin, -margin);
    int indent = m_freqLabel->indent();
    if (indent < 0 && m_freqLabel->frameWidth() > 0)
        indent = m_freqLabel->fontMetrics().horizontalAdvance(QLatin1Char('x')) / 2 - margin;
    if (indent > 0)
        cr.setRight(cr.right() - indent);
    double x = cr.right() + 1 - fm.horizontalAdvance(text);
    int seen = 0;
    for (const QChar c : text) {
        const double adv = fm.horizontalAdvance(c);
        if (c.isDigit()) {
            ++seen;
            if (digits - seen == place)
                return QRectF(x, cr.top() + 1, adv, cr.height() - 2);
        }
        x += adv;
    }
    return {};
}

void VfoWidget::mousePressEvent(QMouseEvent* ev)
{
    ev->accept();
    if (m_collapsed) {
        // Match the painted geometry in paintEvent
        const int badgeSize = 20;
        const int margin = (width() - badgeSize) / 2;
        const QRect txRect(margin, 26, badgeSize, 16);

        // Click on painted TX badge → toggle TX assignment
        if (ev->button() == Qt::LeftButton && txRect.contains(ev->pos())) {
            txBadgeClicked();
            update();  // repaint TX badge color
            return;
        }
        // Build 492 (operator, 17.11: "with both flags collapsed a click on
        // the sub receiver's letter just expanded its flag; it must SWAP,
        // the flags staying collapsed"). The SPLIT VFO's collapsed flag is
        // its letter and TX only: the letter is SWAP as on the open flag;
        // the flag opens and closes with its receiver's (build 484).
        if (m_splitVfo) {
            if (ev->button() == Qt::LeftButton)
                emit swapRequested();
            return;
        }
        // Click anywhere else on collapsed widget → expand (deferred)
        QTimer::singleShot(0, this, [this] {
            setCollapsed(false);
            emit collapseToggledByUser(false);   // build 484
        });
        return;
    }
    // Build 472: on the SPLIT VFO's flag the VFO name is SWAP (the badge sits
    // in m_splitSideBox there, so its geometry is not in this flag's frame).
    if (m_splitVfo) {
        if (ev->button() == Qt::LeftButton && m_sliceBadge && m_sliceBadge->isVisible()
            && m_sliceBadge->rect().contains(m_sliceBadge->mapFrom(this, ev->pos()))) {
            emit swapRequested();
            return;
        }
        if (m_slice)
            emit sliceActivationRequested(m_slice->sliceId());
        return;
    }
    // Click on the slice badge → collapse the flag (deferred)
    if (ev->button() == Qt::LeftButton && m_sliceBadge && m_sliceBadge->isVisible()
        && m_sliceBadge->geometry().contains(ev->pos())) {
        QTimer::singleShot(0, this, [this] {
            setCollapsed(true);
            emit collapseToggledByUser(true);   // build 484
        });
        return;
    }
    // Click on the meter strip → toggle the inline S-Meter / SmartMTR selector.
    if (ev->button() == Qt::LeftButton && m_meterStack
        && m_meterStack->geometry().contains(ev->pos())) {
        if (m_meterMenuRow) {
            setMeterMenuOpen(!m_meterMenuOpen);   // #3773 — m_meterMenuOpen is the open-state source of truth
        }
        return;
    }
    if (m_slice)
        emit sliceActivationRequested(m_slice->sliceId());
}

void VfoWidget::mouseReleaseEvent(QMouseEvent* ev)
{
    ev->accept();
}

// Build 250 (operator, 10.11: "the frequency window is not the top layer: my
// mouse acts on the filter through it"). QWidget's default move and
// double-click handlers IGNORE the event, and Qt then hands it to the parent --
// the SpectrumWidget, which hovers / drags / double-click-tunes the filter
// under the flag. A move without buttons skips a widget that has no mouse
// tracking for the same reason, so the flag tracks the mouse too (constructor).
void VfoWidget::mouseMoveEvent(QMouseEvent* ev)
{
    ev->accept();
}

void VfoWidget::mouseDoubleClickEvent(QMouseEvent* ev)
{
    ev->accept();
}

VfoWidget::~VfoWidget()
{
    // The shadow and the close/lock buttons are children of our parent
    // (SpectrumWidget), not us. During widget tree teardown, Qt may destroy
    // them before us (they're siblings, not children). QPointer auto-nulls when
    // the target is deleted, preventing double-free.
    delete m_shadowWidget.data();
    delete m_fdvTextLabel.data();   // build 338
    delete m_closeSliceBtn.data();
    delete m_lockVfoBtn.data();
    delete m_recordBtn.data();
    delete m_playBtn.data();
    // The label still routes its own teardown events through eventFilter(),
    // whose `obj == m_collapsedFreqLabel` downcasts through QPointer<QLabel> --
    // undefined once ~QLabel has run and the object is only a QWidget (UBSan,
    // #6154). Detach the filter before deleting it.
    if (m_collapsedFreqLabel) {
        m_collapsedFreqLabel->removeEventFilter(this);
    }
    delete m_collapsedFreqLabel.data();
    delete m_collapsedValueLabel.data();   // build 547
}

void VfoWidget::buildUI()
{
    auto* root = new QVBoxLayout(this);
    // Bottom margin (was 0) so the last row of any open tab/menu isn't flush
    // against the flag's bottom edge — the painted rounded background is inset by
    // 1px with rounded corners, so flush content spills a few px outside it.
    root->setContentsMargins(6, 2, 6, 4);
    root->setSpacing(2);

    // ── Header row: ANT1(rx) ANT1(tx) 3.8K  SPLIT TX ──────────────────────
    // Center every field vertically.  The row mixes styled QPushButtons
    // (antenna names — taller than their font box, text vertically centered)
    // with raw QLabels (filter width — box IS the font box, text flush at
    // top).  With AlignTop the visible baseline offset between them was a
    // function of the resolved font's ascent/descent, so it happened to line
    // up under SF (macOS) and visibly split under Segoe UI (Windows) (#4036).
    // AlignVCenter makes the alignment metric-proof regardless of font.
    auto* hdr = new QHBoxLayout;
    m_hdrLayout = hdr;   // build 472: the SPLIT VFO's flag takes TX / name out of it
    hdr->setSpacing(2);
    hdr->setAlignment(Qt::AlignVCenter);

    m_rxAntBtn = new QPushButton("ANT1");
    m_rxAntBtn->setFlat(true);
    AetherSDR::ButtonStyles::apply(m_rxAntBtn, "vfo.ant.rx");
    connect(m_rxAntBtn, &QPushButton::clicked, this, [this] {
        if (!m_slice) {
            return;
        }
        QPointer<SliceModel> slice = m_slice;
        // Nothing real to choose -- the radio published no port and no Kiwi
        // receiver is on offer: refuse visibly instead of opening a menu of
        // invented ANT1/ANT2 whose pick moves the label and nothing else.
        {
            const bool connected = m_radioModel && m_radioModel->isConnected();
            const bool published = !slice->rxAntennaList().isEmpty()
                || (m_radioModel && !m_radioModel->antennaList().isEmpty());
            const bool virtualAntennas = false;  // KiwiSDR removed (ANAN-100D port)
            if (rxAntennaChoiceRefused(connected, published, virtualAntennas)) {
                emit antennaChoiceRefused(false);
                return;
            }
        }
        QStringList menuOptions = rxAntennaOptions();
        if (menuOptions.isEmpty()) {
            menuOptions << QStringLiteral("ANT1") << QStringLiteral("ANT2");
        }
        QMenu* menu = new QMenu(m_rxAntBtn);
        // Same as RxApplet: the entry is labelled with the alias / KiwiSDR
        // profile name, so the tooltip carrying the raw antenna token only
        // renders once the menu opts in (#5546).
        menu->setToolTipsVisible(true);
        connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
        for (const QString& ant : menuOptions) {
            auto* act = menu->addAction(antennaMenuLabel(ant, menuOptions));
            act->setData(ant);
            act->setCheckable(true);
            act->setChecked(ant == slice->rxAntenna());
            act->setToolTip(ant);
            act->setStatusTip(ant);
        }
        connect(menu, &QMenu::triggered, this, [this, slice](QAction* sel) {
            if (!sel || !slice) {
                return;
            }
            const QString token = sel->data().toString();
            emit flexRxAntennaSelected(slice->sliceId());
            if (slice->rxAntenna() != token) { slice->setRxAntenna(token); }
        });
        menu->popup(m_rxAntBtn->mapToGlobal(QPoint(0, m_rxAntBtn->height())));
    });
    hdr->addWidget(m_rxAntBtn);

    m_txAntBtn = new QPushButton("ANT1");
    m_txAntBtn->setFlat(true);
    AetherSDR::ButtonStyles::apply(m_txAntBtn, "vfo.ant.tx");
    connect(m_txAntBtn, &QPushButton::clicked, this, [this] {
        if (!m_slice) return;
        // Same non-blocking shape as the RX antenna menu above: no nested
        // event loop, so widget teardown or a slice change while the popup is
        // open cannot strand a suspended frame (#5566).
        QPointer<SliceModel> slice = m_slice;
        // Same rule for TX, without the Kiwi escape: a virtual receiver is
        // never a transmit destination (AntennaChoiceGate.h).
        {
            const bool connected = m_radioModel && m_radioModel->isConnected();
            const bool published = !m_slice->txAntennaList().isEmpty()
                || (m_radioModel && !m_radioModel->antennaList().isEmpty());
            if (txAntennaChoiceRefused(connected, published)) {
                emit antennaChoiceRefused(true);
                return;
            }
        }
        QMenu* menu = new QMenu(m_txAntBtn);
        menu->setToolTipsVisible(true);  // raw token behind the alias (#5546)
        connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
        const QStringList options = txAntennaOptions();
        for (const QString& ant : options) {
            auto* act = menu->addAction(antennaMenuLabel(ant, options));
            act->setData(ant);
            act->setCheckable(true);
            act->setChecked(ant == m_slice->txAntenna());
            act->setToolTip(ant);
            act->setStatusTip(ant);
        }
        connect(menu, &QMenu::triggered, this, [slice](QAction* sel) {
            if (!sel || !slice) {
                return;
            }
            slice->setTxAntenna(sel->data().toString());
        });
        menu->popup(m_txAntBtn->mapToGlobal(QPoint(0, m_txAntBtn->height())));
    });
    hdr->addWidget(m_txAntBtn);

    m_filterWidthLbl = new QLabel("2.7K");
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_filterWidthLbl, "QLabel { background: transparent; border: none; "
                                     "color: {{color.accent.bright}}; font-size: 13px; font-weight: bold; "
                                     "margin: 0; padding: 0; }");
    hdr->addWidget(m_filterWidthLbl);

    hdr->addStretch(1);

    m_splitBadge = new QPushButton("SPLIT");
    m_splitBadge->setFlat(true);
    m_splitBadge->setFixedHeight(20);  // match TX badge height
    AetherSDR::ButtonStyles::apply(m_splitBadge, "vfo.split.off");
    m_splitBadge->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    connect(m_splitBadge, &QPushButton::clicked, this, [this]() {
        if (m_splitBadge->text() == "SWAP")
            emit swapRequested();
        else
            emit splitToggled();
    });
    // Right-click is where the split offsets, Monitor TX and the remembered
    // audio arrangement live. Without it the arrangement is learned and applied
    // with nothing anywhere to show it exists or to clear it. (#2242, #311)
    m_splitBadge->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_splitBadge, &QPushButton::customContextMenuRequested,
            this, [this](const QPoint& pos) {
        emit splitBadgeMenuRequested(m_splitBadge->mapToGlobal(pos));
    });
    hdr->addWidget(m_splitBadge);

    m_txBadge = new QPushButton("TX");
    m_txBadge->setFixedSize(28, 20);
    updateTxBadgeStyle(false);
    connect(m_txBadge, &QPushButton::clicked, this, [this] { txBadgeClicked(); });
    hdr->addWidget(m_txBadge);

    m_sliceBadge = new QLabel("A");
    m_sliceBadge->setFixedSize(20, 20);
    m_sliceBadge->setAlignment(Qt::AlignCenter);
    m_sliceBadge->setCursor(Qt::ArrowCursor);
    m_sliceBadge->setTextFormat(Qt::RichText);  // slice letter may be HTML (#2606)
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_sliceBadge, "QLabel { background: {{color.background.2}}; color: {{color.text.primary}}; "
        "border-radius: 3px; font-weight: bold; font-size: 11px; }");
    hdr->addWidget(m_sliceBadge);

    root->addLayout(hdr);


    // Close and lock buttons — children of our parent (SpectrumWidget) so they
    // can render outside our bounds. Lifecycle managed by VfoWidget destructor.
    auto* btnParent = parentWidget() ? parentWidget() : this;

    // Shared base style for the four 20x20 slice-side buttons (close, lock,
    // record, play). All use the same background circle so they line up
    // visually when stacked vertically on the slice edge.
    // sliceBtnStyle: the base of the "vfo.slice.*" / "vfo.record*" styles in the
    // button-style catalogue (ButtonStyles.cpp) -- builds 774, 775.

    m_closeSliceBtn = new QPushButton("\xE2\x9C\x95", btnParent);  // ✕
    m_closeSliceBtn->setFixedSize(20, 20);
    AetherSDR::ButtonStyles::apply(m_closeSliceBtn, "vfo.slice.close");
    m_closeSliceBtn->show();
    connect(m_closeSliceBtn, &QPushButton::clicked, this, [this] {
        emit closeSliceRequested();
    });

    m_lockVfoBtn = new QPushButton("\xF0\x9F\x94\x93", btnParent);  // 🔓
    m_lockVfoBtn->setFixedSize(20, 20);
    m_lockVfoBtn->setCheckable(true);
    AetherSDR::ButtonStyles::apply(m_lockVfoBtn, "vfo.slice.lock");
    m_lockVfoBtn->show();
    connect(m_lockVfoBtn, &QPushButton::toggled, this, [this](bool locked) {
        m_lockVfoBtn->setText(locked ? "\xF0\x9F\x94\x92" : "\xF0\x9F\x94\x93");
        emit lockToggled(locked);
    });

    // Record button

    m_recordBtn = new QPushButton(QString::fromUtf8("\xe2\x8f\xba"), btnParent);  // ⏺
    m_recordBtn->setFixedSize(20, 20);
    m_recordBtn->setCheckable(true);
    m_recordBtn->setToolTip("Record slice audio");
    AetherSDR::ButtonStyles::apply(m_recordBtn, "vfo.record");
    m_recordBtn->show();
    connect(m_recordBtn, &QPushButton::clicked, this, [this](bool checked) {
        emit recordToggled(checked);
    });

    // Build 562: the SmartMTR numbers, twice a second.
    {
        auto* valueTimer = new QTimer(this);
        valueTimer->setInterval(500);
        connect(valueTimer, &QTimer::timeout, this, &VfoWidget::smartMtrValueTick);
        valueTimer->start();
    }

    // Record pulse animation
    m_recordPulse = new QTimer(this);
    m_recordPulse->setInterval(500);
    connect(m_recordPulse, &QTimer::timeout, this, [this] {
        if (!m_recordBtn) return;
        static bool dim = false;
        dim = !dim;
        AetherSDR::ButtonStyles::apply(m_recordBtn, dim ? "vfo.record.pulse.dim" : "vfo.record.pulse.bright");
    });

    // Play button
    m_playBtn = new QPushButton(QString::fromUtf8("\xe2\x96\xb6"), btnParent);  // ▶
    m_playBtn->setFixedSize(20, 20);
    m_playBtn->setCheckable(true);
    m_playBtn->setEnabled(false);
    m_playBtn->setToolTip("Play recorded audio");
    AetherSDR::ButtonStyles::apply(m_playBtn, "vfo.slice.play");
    m_playBtn->show();
    connect(m_playBtn, &QPushButton::clicked, this, [this](bool checked) {
        emit playToggled(checked);
    });

    // ── Collapsed-mode frequency label (child of parent like close/lock) ───
    m_collapsedFreqLabel = new QLabel(btnParent);
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_collapsedFreqLabel, "QLabel { background: rgba(10,10,20,220); border: 1px solid rgba(255,255,255,60);"
        " border-radius: 3px; color: {{color.text.primary}}; font-size: 14px; font-weight: bold;"
        " padding: 1px 4px; }");
    m_collapsedFreqLabel->setAlignment(Qt::AlignCenter);
    m_collapsedFreqLabel->hide();
    // Right-click → Add Spot must work in collapsed mode too (#4455); without
    // this, clicks fall through to the SpectrumWidget underneath, which
    // reports the cursor's step-snapped frequency instead of the VFO's.
    m_collapsedFreqLabel->installEventFilter(this);

    // Build 547 (operator, 20.11): the SmartMTR numbers under the collapsed
    // flag's frequency, in one line. Build 548: drawn as the spectrum overlay
    // drew them (OutlinedValueLabel), no plate.
    m_collapsedValueLabel = new OutlinedValueLabel(btnParent);
    m_collapsedValueLabel->setTextFormat(Qt::PlainText);
    m_collapsedValueLabel->hide();

    // ── Frequency row (right-aligned, double-click to edit) ────────────────
    m_freqStack = new QStackedWidget;
    m_freqStack->setFixedHeight(30);

    m_freqLabel = new QLabel("14.225.000");
    // font-family resolves via the user-pickable font.family.freq token —
    // RxApplet's frequency label reads the same token so both surfaces
    // re-theme in lockstep when the operator picks a new family in the
    // Theme Editor.
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_freqLabel, "QLabel { background: transparent;"
                                " border: 1px solid rgba(255,255,255,80);"
                                " border-radius: 3px;"
                                " color: {{color.text.primary}}; font-size: {{font.size.freq}}px; font-weight: bold;"
                                " font-family: \"{{font.family.freq}}\";"
                                " padding: 0 0 0 2px; }");
    m_freqLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_freqLabel->installEventFilter(this);
    m_freqLabel->setMouseTracking(true);   // build 872: the digit under the cursor
    m_freqStack->addWidget(m_freqLabel);

    auto* freqEdit = new FreqLineEdit;
    m_freqEdit = freqEdit;
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_freqEdit, "QLineEdit { background: {{color.background.0}}; border: 1px solid {{color.accent}};"
        " border-radius: 3px; color: #00e5ff; font-size: 22px;"
        " font-family: \"{{font.family.freq}}\";"
        " font-weight: bold; padding: 0 2px 0 0; }");
    m_freqEdit->setAlignment(Qt::AlignRight);
    // Size to fit "0000.000.000" at the label font size (4-digit MHz for XVTR/SHF)
    QFont labelFont;
    labelFont.setPixelSize(26);
    labelFont.setBold(true);
    const int stackW = QFontMetrics(labelFont).horizontalAdvance("0000.000.000") + 8;
    m_freqStack->setFixedWidth(stackW);
    freqEdit->setHintText("MHz (e.g. 14.225)");
    m_freqEdit->installEventFilter(this);
    m_freqStack->addWidget(m_freqEdit);
    m_freqStack->setCurrentIndex(0);  // show label by default

    connect(m_freqEdit, &QLineEdit::returnPressed, this, [this] {
        const QString text = m_freqEdit->text().trimmed();
        if (!text.isEmpty()) {
            bool ok = false;
            double freqMhz = 0.0;

            // Try parsing as MHz (e.g. "14.225", "14.225.000", "14225", "14225.0")
            QString clean = FrequencyEntryParser::normalizedMhzText(text);
            freqMhz = clean.toDouble(&ok);
            const bool explicitMhzEntry = FrequencyEntryParser::isExplicitMhzEntry(text, clean);

            // If value looks like Hz or kHz (> 54 MHz is out of HF range)
            // Context-aware parsing: on XVTR bands, accept higher freqs
            const bool onXvtr = m_slice &&
                (m_slice->rxAntenna().startsWith("XVT") || m_slice->frequency() > 54.0);
            const bool highExplicitMhzEntry = ok && explicitMhzEntry && freqMhz > 54.0;
            const double maxMhz = (onXvtr || highExplicitMhzEntry) ? 50000.0 : 54.0;

            if (onXvtr) {
                // 3-digit-band convenience: on 2m/70cm a bare integer like
                //   1446 → 144.6, 14696 → 146.96, 144600 → 144.600
                // Only fire when slice is in 100-999 MHz range; for 23cm
                // and microwave bands a bare integer is the MHz itself
                // (e.g. 1296 on 23cm means 1296 MHz, not 129.6 MHz).
                const double sliceMhz = m_slice->frequency();
                const bool threeDigitBand = sliceMhz >= 100.0 && sliceMhz < 1000.0;
                if (ok && threeDigitBand && freqMhz > 450.0 && !clean.contains('.')) {
                    int digits = clean.length();
                    if (digits >= 4) {
                        clean.insert(3, '.');
                        freqMhz = clean.toDouble(&ok);
                    }
                }
            } else if (!highExplicitMhzEntry) {
                // HF: 14225 = kHz, 14225000 = Hz
                if (ok && freqMhz > 54000.0)
                    freqMhz /= 1e6;
                else if (ok && freqMhz > 54.0)
                    freqMhz /= 1e3;
            }

            if (ok && freqMhz >= 0.001 && freqMhz <= maxMhz && m_slice)
                emit directEntryCommitted(freqMhz, m_directEntrySource);
        }
        m_directEntrySource = "vfo-direct-entry";
        m_freqStack->setCurrentIndex(0);  // back to label
    });
    connect(m_freqEdit, &QLineEdit::editingFinished, this, [this] {
        m_directEntrySource = "vfo-direct-entry";
        m_freqStack->setCurrentIndex(0);
    });

    // ── Frequency row: [RADE badge] [stretch] [frequency] ───────────────
    {
        auto* freqRow = new QHBoxLayout;
        freqRow->setContentsMargins(0, 0, 0, 0);
        freqRow->setSpacing(4);
#ifdef HAVE_RADE
        m_radeStatusLabel = new QLabel;
        // Build 342: two lines (SNR, frequency offset), from the top of the row.
        m_radeStatusLabel->setFixedHeight(30);
        m_radeStatusLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        m_radeStatusLabel->setTextFormat(Qt::RichText);
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_radeStatusLabel, "QLabel { color: {{color.accent}}; font-size: 11px; font-weight: bold;"
            " background: transparent; border: none; padding: 0; margin: 0; }");
        m_radeStatusLabel->hide();
        freqRow->addWidget(m_radeStatusLabel);
#endif
        // Build 545 (operator, 20.11: "the SmartMTR numbers are drawn below
        // the flag -- put them before the frequency field, in the colour of
        // the mode button's text"). The label takes the row's free space in
        // place of the stretch: its width never moves the frequency, a text
        // too long for the gap is cut. Clicks pass through as they did.
        m_smartMtrValueLabel = new CenteredLinesLabel;   // build 676
        m_smartMtrValueLabel->setFixedHeight(30);
        // Build 556 (operator, 20.11: "the S value centred over the dB value
        // under it"): the label is as wide as its text (set with the text,
        // never wider than the gap) and centres its lines; the stretch
        // after it keeps the frequency on the right.
        m_smartMtrValueLabel->setFixedWidth(0);
        m_smartMtrValueLabel->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
        m_smartMtrValueLabel->setTextFormat(Qt::PlainText);
        m_smartMtrValueLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
        // #a8b5c3 = the tab texts (kTabLblNormal).
        m_smartMtrValueLabel->setStyleSheet(
            "QLabel { color: #a8b5c3; font-size: 11px; font-weight: bold;"
            " background: transparent; border: none; padding: 0; margin: 0; }");
        // ANAN fork build 714 (operator, 25.11: "on the expanded flag centre
        // both lines over each other and bring them up to the frequency
        // field, two spaces from it, for the flag on the left and on the
        // right"; receive and transmit). The stretch now goes before the
        // label, so the label ends at the frequency field; the gap is two
        // spaces of the label's font, kept inside the label (CenteredLinesLabel
        // right pad) with no row spacing between the two.
        freqRow->setSpacing(0);
        freqRow->addStretch(1);
        freqRow->addWidget(m_smartMtrValueLabel);
        freqRow->addWidget(m_freqStack);
        m_freqRow = freqRow;
        // Build 472: the TX button over the VFO name, right of the frequency,
        // on the SPLIT VFO's flag only (setSplitVfoMode).
        m_splitSideBox = new QWidget(this);
        m_splitSideBox->setAttribute(Qt::WA_TranslucentBackground);
        {
            auto* side = new QVBoxLayout(m_splitSideBox);
            side->setContentsMargins(0, 0, 0, 0);
            side->setSpacing(2);
        }
        m_splitSideBox->hide();
        freqRow->addWidget(m_splitSideBox);
        root->addLayout(freqRow);
    }

    m_captureStatusLabel = new QLabel(tr("OUT OF CAPTURE"));
    m_captureStatusLabel->setObjectName(QStringLiteral("sliceCaptureStatus"));
    m_captureStatusLabel->setAccessibleName(tr("Receive status: out of capture"));
    m_captureStatusLabel->setAccessibleDescription(tr(
        "This slice is parked because its full filter passband is outside the usable capture. "
        "Audio and decoders resume when capture returns."));
    AetherSDR::ThemeManager::instance().applyStyleSheet(m_captureStatusLabel,
        "QLabel { color: {{color.accent.warning}}; font-size: 10px; font-weight: bold; "
        "background: transparent; border: none; }");
    m_captureStatusLabel->hide();
    root->addWidget(m_captureStatusLabel);

#ifdef HAVE_RADE
    // ── RADE info row: [callsign] [SNR] [offset] [stretch] ──────────────
    // Hidden when RADE inactive; appears below frequency, above S-meter.
    {
        m_radeInfoRow = new QWidget;
        m_radeInfoRow->setAttribute(Qt::WA_TranslucentBackground);
        m_radeInfoRow->setFixedHeight(16);
        m_radeInfoRow->hide();

        auto* infoLayout = new QHBoxLayout(m_radeInfoRow);
        infoLayout->setContentsMargins(0, 0, 0, 0);
        infoLayout->setSpacing(6);

        const QString infoStyle =
            "QLabel { color: #8090a0; font-size: 10px;"
            " background: transparent; border: none; padding: 0; margin: 0; }";

        m_radeCallsignLabel = new QLabel;
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_radeCallsignLabel, "QLabel { color: {{color.accent}}; font-size: 10px; font-weight: bold;"
            " background: transparent; border: none; padding: 0; margin: 0; }");
        m_radeCallsignLabel->hide();
        infoLayout->addWidget(m_radeCallsignLabel);

        m_radeSnrLabel = new QLabel("---");
        m_radeSnrLabel->setStyleSheet(infoStyle);
        infoLayout->addWidget(m_radeSnrLabel);

        m_radeOffsetLabel = new QLabel;
        m_radeOffsetLabel->setStyleSheet(infoStyle);
        m_radeOffsetLabel->hide();
        infoLayout->addWidget(m_radeOffsetLabel);

        infoLayout->addStretch(1);

        root->addWidget(m_radeInfoRow);
    }
#endif

    // ── Meter area: stacked S-meter / SmartMTR ─────────────────────────────
    // Page 0 (standard): S-meter bar painted in paintEvent over a transparent
    // spacer (75%) + dBm label (25%).  Page 1: the SmartMTR component, full
    // width.  Which page is shown is driven globally by MeterViewController;
    // the whole strip is the click target for the meter-view menu (see
    // mousePressEvent).
    // TabStack sizes to the *current* page, so the S-meter and SmartMTR pages
    // can each declare their own height and the flag adapts when toggling
    // between them (no shared fixed height). (#SmartMTR)
    m_meterStack = new TabStack(this);
    m_meterStack->setAttribute(Qt::WA_TranslucentBackground);
    m_meterStack->setAccessibleName(tr("Signal meter"));
    m_meterStack->setAccessibleDescription(
        tr("Click to reveal the SmartMTR settings"));   // build 581
    // Clickable control → hand cursor (children are mouse-transparent, so the
    // cursor falls through to the strip).
    m_meterStack->setCursor(Qt::ArrowCursor);

    auto* stdMeterPage = new QWidget;
    stdMeterPage->setAttribute(Qt::WA_TranslucentBackground);
    // The whole meter strip is one click target (toggles the selector); make its
    // contents mouse-transparent so clicks fall through to mousePressEvent.
    stdMeterPage->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto* meterRow = new QHBoxLayout(stdMeterPage);
    meterRow->setContentsMargins(0, 0, 0, 0);
    meterRow->setSpacing(4);

    // Original S-meter row geometry (restored): 22px spacer reserves the strip,
    // the S-meter bar/scale/labels are painted over it in paintEvent.  Keeping
    // this exactly as the pre-SmartMTR layout makes the S-meter pixel-identical.
    auto* sMeterSpacer = new QWidget;
    sMeterSpacer->setFixedHeight(22);
    sMeterSpacer->setAttribute(Qt::WA_TranslucentBackground);
    sMeterSpacer->setAttribute(Qt::WA_TransparentForMouseEvents);
    sMeterSpacer->setStyleSheet("QWidget { background: transparent; }");
    meterRow->addWidget(sMeterSpacer, 3);  // 75%

    m_dbmLabel = new QLabel("-95 dBm");
    // Build 448: as light as the tabs (it stood out dim beside them).
    m_dbmLabel->setStyleSheet("QLabel { background: transparent; border: none; "
                               "color: #c8d8e8; font-size: 11px; }");
    m_dbmLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_dbmLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
    meterRow->addWidget(m_dbmLabel, 1);    // 25%
    m_meterStack->addWidget(stdMeterPage);

    m_smartMtrWidget = new SmartMtrWidget;
    m_meterStack->addWidget(m_smartMtrWidget);
    // The extremes value labels are drawn by SpectrumWidget's overlay pass (so
    // they sit on top of the slice). Bridge the meter's repaints to a throttled
    // overlay refresh request.
    m_labelDirtyClock.start();
    connect(m_smartMtrWidget, &SmartMtrWidget::repainted, this,
            &VfoWidget::onSmartMtrRepainted);
    // No seed here: m_smartMtr is still false during buildUI, so pushSmartMtrInput()
    // would early-return. applyMeterView() (run from the constructor) seeds the
    // meter when the persisted choice is SmartMTR.

    root->addWidget(m_meterStack);

    // Underline-room spacer: a thin strip between the meter and the tab bar,
    // shown ONLY while the meter selector is open.  It gives the curved
    // underline clean room below the indicator (the S-meter's scale labels
    // otherwise sit flush against the tabs).  Hidden → the meter area is
    // pixel-identical to the original; shown → tabs shift down a few px. (#SmartMTR)
    m_meterUnderlineRoom = new QWidget;
    m_meterUnderlineRoom->setFixedHeight(3);
    m_meterUnderlineRoom->setAttribute(Qt::WA_TranslucentBackground);
    m_meterUnderlineRoom->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_meterUnderlineRoom->hide();
    root->addWidget(m_meterUnderlineRoom);

    // ── Meter-view selector row (S-Meter / SmartMTR) ───────────────────────
    // Inline panel revealed by clicking the meter strip — NOT a popup.  Added
    // to the layout BELOW the tab bar (see further down) so it drops down under
    // the DSP / Mode / X/RIT / DAX line like the tab menus.  The two buttons
    // match the DSP NR/NB/ANF toggles; the selected one uses the enabled-filter
    // (blue) checked style.  The choice routes through MeterViewController so it
    // applies globally and persists.
    m_meterMenuRow = new QWidget;
    m_meterMenuRow->setAttribute(Qt::WA_TranslucentBackground);
    // Outer layout stacks the selector buttons over the SmartMTR-only options.
    auto* meterMenuOuter = new QVBoxLayout(m_meterMenuRow);
    // Small bottom margin so the contents aren't flush against the flag's edge.
    meterMenuOuter->setContentsMargins(0, 0, 0, 6);
    meterMenuOuter->setSpacing(5);

    // Selector buttons live in their own horizontal row.
    auto* meterBtnRow = new QWidget;
    meterBtnRow->setAttribute(Qt::WA_TranslucentBackground);
    auto* meterMenuLayout = new QHBoxLayout(meterBtnRow);
    meterMenuLayout->setContentsMargins(0, 0, 0, 0);
    meterMenuLayout->setSpacing(3);

    m_sMeterOptBtn = new QPushButton(tr("S-Meter"));
    m_sMeterOptBtn->setCheckable(true);
    m_sMeterOptBtn->setFixedHeight(26);
    AetherSDR::ButtonStyles::apply(m_sMeterOptBtn, "vfo.meter");
    m_sMeterOptBtn->setAccessibleName(tr("Standard S-Meter view"));
    m_sMeterOptBtn->setCursor(Qt::ArrowCursor);
    meterMenuLayout->addWidget(m_sMeterOptBtn, 1);

    m_smartMtrOptBtn = new QPushButton(tr("SmartMTR"));
    m_smartMtrOptBtn->setCheckable(true);
    m_smartMtrOptBtn->setFixedHeight(26);
    AetherSDR::ButtonStyles::apply(m_smartMtrOptBtn, "vfo.meter");
    m_smartMtrOptBtn->setAccessibleName(tr("SmartMTR view"));
    m_smartMtrOptBtn->setCursor(Qt::ArrowCursor);
    meterMenuLayout->addWidget(m_smartMtrOptBtn, 1);

    // Per spec: the menu buttons ONLY change which meter is shown — they do
    // NOT close the menu.  The menu is opened/closed solely by clicking the
    // meter strip itself (see mousePressEvent).
    connect(m_sMeterOptBtn, &QPushButton::clicked, this, [this] {
        MeterViewController::instance().setSmartMtr(false);
        syncMeterMenuButtons();  // re-assert state if it was already selected
    });
    connect(m_smartMtrOptBtn, &QPushButton::clicked, this, [this] {
        MeterViewController::instance().setSmartMtr(true);
        syncMeterMenuButtons();
    });

    meterMenuOuter->addWidget(meterBtnRow);
    // ANAN fork build 581 (operator, 21.11): no meter type choice any more --
    // the menu holds the SmartMTR settings only.
    meterBtnRow->hide();

    // ── SmartMTR-only options (vertical) ───────────────────────────────────
    // Shown below the selector buttons; disabled while the standard S-meter is
    // selected (these tune the SmartMTR view only).  Persisted via
    // DisplaySettings; the rendering layer consumes them in a follow-up.
    using DS = DisplaySettings;

    // Thin horizontal separator matching the selector's border colour.
    auto makeSeparator = []() {
        auto* line = new QFrame;
        line->setFrameShape(QFrame::HLine);
        line->setFrameShadow(QFrame::Plain);
        line->setFixedHeight(1);
        line->setStyleSheet(
            "QFrame { border: none; background: #304050; max-height: 1px; }");
        line->setAttribute(Qt::WA_TransparentForMouseEvents);
        return line;
    };
    // Label preceding a select control, on the same row as its combo.
    auto makeOptLabel = [](const QString& text) {
        auto* lbl = new QLabel(text);
        // :disabled dims the label when its row is disabled — a render()-compatible
        // replacement for the old QGraphicsOpacityEffect (which QWidget::render()
        // can't rasterize, so it blanked these rows in GPU flag sprites).
        lbl->setStyleSheet("QLabel { background: transparent; border: none; "
                           "color: #c8d8e8; font-size: 12px; }"
                           + kDisabledLabelRule);
        return lbl;
    };

    // Build 581: the separator under the (hidden) selector row goes too.

    // Shared styling for the SmartMTR option checkboxes.
    auto styleMeterCheck = [](QCheckBox* c) {
        c->setCursor(Qt::ArrowCursor);
        AetherSDR::ButtonStyles::apply(c, "vfo2.c");
    };

    // Show extremes — checkbox.
    m_showExtremesChk = new QCheckBox(tr("Show extremes"));
    m_showExtremesChk->setChecked(DS::showExtremes());
    styleMeterCheck(m_showExtremesChk);
    meterMenuOuter->addWidget(m_showExtremesChk);

    // Extremes speed — Slow / Medium / Fast.
    auto* speedRow = new QWidget;
    speedRow->setAttribute(Qt::WA_TranslucentBackground);
    auto* speedLayout = new QHBoxLayout(speedRow);
    speedLayout->setContentsMargins(0, 0, 0, 0);
    speedLayout->setSpacing(4);
    speedLayout->addWidget(makeOptLabel(tr("Extremes speed")));
    m_extremesSpeedCmb = new QComboBox;
    m_extremesSpeedCmb->addItem(tr("Slow"), int(DS::ExtremesSpeed::Slow));
    m_extremesSpeedCmb->addItem(tr("Medium"), int(DS::ExtremesSpeed::Medium));
    m_extremesSpeedCmb->addItem(tr("Fast"), int(DS::ExtremesSpeed::Fast));
    m_extremesSpeedCmb->setCurrentIndex(
        m_extremesSpeedCmb->findData(int(DS::extremesSpeed())));
    AetherSDR::applyComboStyle(m_extremesSpeedCmb);
    speedLayout->addWidget(m_extremesSpeedCmb, 1);
    m_speedRow = speedRow;  // disabled as a unit → label + combo dim via :disabled
    meterMenuOuter->addWidget(speedRow);

    meterMenuOuter->addWidget(makeSeparator());

    // Show values — None / Signal / Extremes.
    auto* valuesRow = new QWidget;
    valuesRow->setAttribute(Qt::WA_TranslucentBackground);
    auto* valuesLayout = new QHBoxLayout(valuesRow);
    valuesLayout->setContentsMargins(0, 0, 0, 0);
    valuesLayout->setSpacing(4);
    valuesLayout->addWidget(makeOptLabel(tr("Show values")));
    m_showValuesCmb = new QComboBox;
    m_showValuesCmb->addItem(tr("None"), int(DS::MeterValues::None));
    m_showValuesCmb->addItem(tr("Signal"), int(DS::MeterValues::Signal));
    m_showValuesCmb->addItem(tr("Extremes"), int(DS::MeterValues::Extremes));
    m_showValuesCmb->setCurrentIndex(
        m_showValuesCmb->findData(int(DS::showValues())));
    AetherSDR::applyComboStyle(m_showValuesCmb);
    valuesLayout->addWidget(m_showValuesCmb, 1);
    m_valuesRow = valuesRow;
    meterMenuOuter->addWidget(valuesRow);

    meterMenuOuter->addWidget(makeSeparator());

    // TX meter — None / Mic Level. While transmitting, None keeps the RX signal
    // scale and Mic Level swaps to the mic-level (dBFS) scale for the duration
    // of TX.
    auto* txMeterRow = new QWidget;
    txMeterRow->setAttribute(Qt::WA_TranslucentBackground);
    auto* txMeterLayout = new QHBoxLayout(txMeterRow);
    txMeterLayout->setContentsMargins(0, 0, 0, 0);
    txMeterLayout->setSpacing(4);
    txMeterLayout->addWidget(makeOptLabel(tr("TX meter")));
    m_txMeterCmb = new QComboBox;
    m_txMeterCmb->addItem(tr("None"), int(DS::TxMeter::None));
    m_txMeterCmb->addItem(tr("Mic Level"), int(DS::TxMeter::MicLevel));
    m_txMeterCmb->addItem(tr("SWR"), int(DS::TxMeter::SWR));
    m_txMeterCmb->addItem(tr("Power"), int(DS::TxMeter::Power));
    m_txMeterCmb->addItem(tr("Compression"), int(DS::TxMeter::Compression));
    m_txMeterCmb->addItem(tr("ALC"), int(DS::TxMeter::Alc));   // build 1009
    m_txMeterCmb->setCurrentIndex(m_txMeterCmb->findData(int(DS::txMeter())));
    AetherSDR::applyComboStyle(m_txMeterCmb);
    txMeterLayout->addWidget(m_txMeterCmb, 1);
    m_txMeterRow = txMeterRow;
    meterMenuOuter->addWidget(txMeterRow);

    // Show meter type — checkbox. Draws a short label (MIC/SWR/PWR/COMP) inside the
    // SmartMTR hole identifying the active TX meter. Only meaningful with a TX meter
    // selected, so it disables for None (see syncSmartMtrSettingsState).
    m_showTxMeterTypeChk = new QCheckBox(tr("Show meter type"));
    m_showTxMeterTypeChk->setChecked(DS::showTxMeterType());
    styleMeterCheck(m_showTxMeterTypeChk);
    meterMenuOuter->addWidget(m_showTxMeterTypeChk);

    // Persist + re-evaluate enable/disable rules on change.  Toggling "Show
    // extremes" off disables "Extremes speed" and, if "Show values" is set to
    // Extremes, snaps it back to None (handled in syncSmartMtrSettingsState).
    // Route through MeterViewController so the change persists AND broadcasts to
    // every open flag (extremesChanged() → pushSmartMtrOptions on each).
    connect(m_showExtremesChk, &QCheckBox::toggled, this, [this](bool on) {
        MeterViewController::instance().setShowExtremes(on);
        syncSmartMtrSettingsState();
    });
    connect(m_extremesSpeedCmb, &QComboBox::currentIndexChanged, this,
            [this](int) {
        MeterViewController::instance().setExtremesSpeed(
            static_cast<DisplaySettings::ExtremesSpeed>(
                m_extremesSpeedCmb->currentData().toInt()));
    });
    connect(m_showValuesCmb, &QComboBox::currentIndexChanged, this, [this](int) {
        MeterViewController::instance().setShowValues(
            static_cast<DisplaySettings::MeterValues>(
                m_showValuesCmb->currentData().toInt()));
    });
    connect(m_txMeterCmb, &QComboBox::currentIndexChanged, this, [this](int) {
        MeterViewController::instance().setTxMeter(
            static_cast<DisplaySettings::TxMeter>(
                m_txMeterCmb->currentData().toInt()));
    });
    connect(m_showTxMeterTypeChk, &QCheckBox::toggled, this, [this](bool on) {
        MeterViewController::instance().setShowTxMeterType(on);
        syncSmartMtrSettingsState();
    });

    syncSmartMtrSettingsState();  // initial enable/disable per current state

    m_meterMenuRow->hide();  // hidden until the meter strip is clicked
    // NOTE: added to the root layout below the tab bar (see after m_tabBar).

    // ── Tab bar ────────────────────────────────────────────────────────────
    m_tabBar = new QWidget;
    m_tabBar->setAttribute(Qt::WA_TranslucentBackground);
    m_tabBar->setStyleSheet("QWidget { background: transparent; }");
    auto* tabLayout = new QHBoxLayout(m_tabBar);
    tabLayout->setContentsMargins(0, 0, 0, 0);
    tabLayout->setSpacing(0);

    const QStringList tabLabels = {QString(), "DSP", "USB", "X/RIT", "DAX"};
    m_daxTabIndex = tabLabels.indexOf(QLatin1String("DAX"));
    for (int i = 0; i < tabLabels.size(); ++i) {
        if (i > 0) {
            auto* sep = new QLabel("|");
            sep->setStyleSheet("QLabel { background: transparent; border: none; "
                               "color: rgba(255, 255, 255, 192); font-size: 13px; padding: 0; }");
            sep->setFixedWidth(6);
            sep->setAlignment(Qt::AlignCenter);
            tabLayout->addWidget(sep);
            m_tabSeparators.append(sep);
        }
        auto* btn = new QPushButton(tabLabels[i]);
        btn->setFlat(true);
        btn->setCheckable(true);
        AetherSDR::ButtonStyles::apply(btn, "vfo.tab");
        btn->setFixedHeight(24);
        btn->setCursor(Qt::ArrowCursor);
        btn->setFocusPolicy(Qt::TabFocus);
        connect(btn, &QPushButton::clicked, this, [this, i]() { showTab(i); });
        if (i == 0) {
            applyAudioIcon(btn, AudioIcon::Speaker, false, 16, QColor(kTabLblColor));
            // Right-click on speaker tab toggles mute directly
            btn->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(btn, &QPushButton::customContextMenuRequested, this, [this](const QPoint&) {
                AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
                if (m_slice) m_slice->setAudioMute(!m_slice->audioMute());
            });
        }
        tabLayout->addWidget(btn, 1);
        m_tabBtns.append(btn);
    }
    root->addWidget(m_tabBar);

    // Meter-view selector drops down just below the tab bar, like the tab
    // menus (built earlier; placed here for the below-tabs layout position).
    root->addWidget(m_meterMenuRow);

    // ── Tab content (stacked) ──────────────────────────────────────────────
    m_tabStack = new TabStack(this);
    m_tabStack->hide();
    buildTabContent();
    root->addWidget(m_tabStack);

    // Accessible names for VoiceOver / screen reader support (#870, #3288)
    const QStringList tabA11yNames = {
        tr("Audio settings"),
        tr("DSP settings"),
        tr("Mode settings"),
        tr("X/RIT settings"),
        tr("DAX settings"),
    };
    for (int i = 0; i < m_tabBtns.size(); ++i)
        m_tabBtns[i]->setAccessibleName(tabA11yNames[i]);
    // Build 448: say what each tab opens (new users did not find FTX under
    // the mode tab).
    const QStringList tabTips = {
        tr("Audio: volume, pan, mute (right-click: mute)"),
        tr("DSP: noise reduction, noise blanker, notch, AGC"),
        tr("Mode: SSB, CW, AM, FM, digital, FTX (FT8 / FT4 / WSPR / JS8), FreeDV"),
        tr("X/RIT: receive and transmit offsets"),
        tr("DAX: digital audio channel"),
    };
    for (int i = 0; i < m_tabBtns.size() && i < tabTips.size(); ++i)
        m_tabBtns[i]->setToolTip(tabTips[i]);

    m_rxAntBtn->setAccessibleName("RX antenna");
    m_txAntBtn->setAccessibleName("TX antenna");
    m_filterWidthLbl->setAccessibleName("Filter width");
    m_splitBadge->setAccessibleName("Split mode");
    m_splitBadge->setAccessibleDescription("Toggle split transmit frequency");
    m_txBadge->setAccessibleName("TX slice selector");
    m_sliceBadge->setAccessibleName("Slice letter");
    m_freqLabel->setAccessibleName("Frequency display");
    m_freqEdit->setAccessibleName("Frequency entry");
    m_freqEdit->setAccessibleDescription("Type a frequency in MHz and press Enter");
    m_closeSliceBtn->setAccessibleName("Close slice");
    m_lockVfoBtn->setAccessibleName("VFO lock");
    m_recordBtn->setAccessibleName("Record slice audio");
    m_playBtn->setAccessibleName("Play recorded audio");
    m_dbmLabel->setAccessibleName("Signal level dBm");

    // Give every interactive field the hand cursor (see applyInteractiveCursors).
    applyInteractiveCursors();

    relayoutToCurrentContent();
}

// Every clickable/scrollable control in the flag gets Qt::ArrowCursor so
// hovering it signals interactivity.  Historically only a handful of fields
// called setCursor() (the slice-letter badge, the tab bar, the meter strip), so
// the cursor changed only over the slice badge and the rest of the flag felt
// dead — the "only works on slice A" report (#4036).  Sweeping by widget type
// keeps it consistent and, because it re-runs after rebuildFilterButtons(),
// covers the dynamically rebuilt filter / autotune / marker / adaptive controls
// too.  Static readouts (filter-width, dBm) are plain QLabels and stay arrow.
void VfoWidget::applyInteractiveCursors()
{
    const auto setHand = [](QWidget* w) {
        if (w) {
            w->setCursor(Qt::ArrowCursor);
        }
    };

    for (auto* b : findChildren<QAbstractButton*>()) {
        setHand(b);
    }
    for (auto* c : findChildren<QComboBox*>()) {
        setHand(c);
    }
    for (auto* s : findChildren<ScrollableLabel*>()) {
        setHand(s);
    }

    // The frequency readout is a plain QLabel but is fully interactive
    // (scroll-to-tune, double-click to edit, right-click "Add Spot" menu).
    setHand(m_freqLabel);

    // The four slice-edge buttons are parented to the panadapter (so they can
    // render outside our bounds), not to us, so findChildren() can't reach them.
    setHand(m_closeSliceBtn);
    setHand(m_lockVfoBtn);
    setHand(m_recordBtn);
    setHand(m_playBtn);
}

// ── Tab content ───────────────────────────────────────────────────────────────

void VfoWidget::buildTabContent()
{
    // Tab 0: Audio
    {
        auto* m_audioTab = new QWidget;
        auto* vb = new QVBoxLayout(m_audioTab);
        vb->setContentsMargins(2, 2, 2, 2);
        vb->setSpacing(2);

        // AF row: mute-toggle label + gain slider
        auto* gainRow = new QHBoxLayout;
        gainRow->setSpacing(3);
        m_muteBtn = new QPushButton(QStringLiteral("AF"));
        applyAudioIcon(m_muteBtn, AudioIcon::Speaker, false, 16);
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this] {
            const bool muted = m_slice && m_slice->audioMute();
            applyAudioIcon(m_muteBtn, AudioIcon::Speaker, muted, 16);
            applyAudioIcon(m_tabBtns[0], AudioIcon::Speaker, muted, 16, QColor(kTabLblColor));
        });
        m_muteBtn->setAccessibleName("Slice audio mute");
        m_muteBtn->setCheckable(true);
        m_muteBtn->setFixedHeight(20);
        m_muteBtn->setFixedWidth(60);
        AetherSDR::ButtonStyles::apply(m_muteBtn, "vfo.mute");
        gainRow->addWidget(m_muteBtn);
        m_afGainSlider = new GuardedSlider(Qt::Horizontal);
        m_afGainSlider->setAccessibleName("AF gain");
        m_afGainSlider->setAccessibleDescription("Audio output volume for this slice");
        m_afGainSlider->setRange(0, 100);
        applyPrimarySliderStyle(m_afGainSlider);
        gainRow->addWidget(m_afGainSlider, 1);
        auto* afVal = new QLabel("0");
        afVal->setStyleSheet(kLabelStyle);
        afVal->setFixedWidth(20);
        afVal->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        gainRow->addWidget(afVal);
        vb->addLayout(gainRow);

        // SQL row
        auto* sqlRow = new QHBoxLayout;
        sqlRow->setSpacing(3);
        m_sqlBtn = new QPushButton("SQL");
        m_sqlBtn->setAccessibleName("Squelch");
        m_sqlBtn->setCheckable(true);
        m_sqlBtn->setFixedHeight(20);
        AetherSDR::ButtonStyles::apply(m_sqlBtn, "vfo.dsp.caption");
        sqlRow->addWidget(m_sqlBtn);
        m_sqlSlider = new GuardedSlider(Qt::Horizontal);
        m_sqlSlider->setAccessibleName("Squelch threshold");
        m_sqlSlider->setRange(0, 100);
        m_sqlSlider->setValue(20);
        applyPrimarySliderStyle(m_sqlSlider);
        sqlRow->addWidget(m_sqlSlider, 1);
        m_sqlValueLbl = new QLabel("20");
        m_sqlValueLbl->setStyleSheet(kLabelStyle);
        m_sqlValueLbl->setFixedWidth(20);
        m_sqlValueLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        sqlRow->addWidget(m_sqlValueLbl);
        vb->addLayout(sqlRow);

        // AGC-T row: mode combo + threshold slider
        auto* agcRow = new QHBoxLayout;
        agcRow->setSpacing(3);
        m_agcCmb = new GuardedComboBox;
        m_agcCmb->setAccessibleName("AGC mode");
        m_agcCmb->addItems({"Off", "Slow", "Med", "Fast"});
        m_agcCmb->setFixedHeight(20);
        m_agcCmb->setFixedWidth(60);
        m_sqlBtn->setFixedWidth(60);  // match AGC combo width
        AetherSDR::applyComboStyle(m_agcCmb);
        agcRow->addWidget(m_agcCmb);
        m_agcTSlider = new GuardedSlider(Qt::Horizontal);
        m_agcTSlider->setAccessibleName("AGC threshold");
        m_agcTSlider->setRange(0, 100);
        m_agcTSlider->setValue(65);
        applyPrimarySliderStyle(m_agcTSlider);
        agcRow->addWidget(m_agcTSlider, 1);
        m_agcValueLbl = new QLabel("65");
        m_agcValueLbl->setStyleSheet(kLabelStyle);
        m_agcValueLbl->setFixedWidth(20);
        m_agcValueLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        agcRow->addWidget(m_agcValueLbl);
        m_autoAgcTButton = new QPushButton(tr("Auto"));
        m_autoAgcTButton->setObjectName(QStringLiteral("sliceAutoAgcT"));
        m_autoAgcTButton->setAccessibleName(tr("Auto AGC-T"));
        m_autoAgcTButton->setCheckable(true);
        m_autoAgcTButton->setFixedSize(40, 20);
        m_autoAgcTButton->setEnabled(false);
        ThemeManager::instance().applyStyleSheet(m_autoAgcTButton,
            "QPushButton { background: {{color.canon.control}}; "
            "border: 1px solid {{color.canon.lineHi}}; border-radius: 3px; "
            "color: {{color.canon.cyan}}; font-size: 10px; padding: 1px 2px; }"
            "QPushButton:hover { background: {{color.canon.nested}}; }"
            "QPushButton:checked { background: {{color.canon.cyan}}; "
            "color: {{color.canon.onAccent}}; }"
            "QPushButton:disabled { color: {{color.canon.muted}}; }");
        connect(m_autoAgcTButton, &QPushButton::clicked, this, [this] {
            // ANAN-100D port: Auto = the AGC follows the noise floor.
            if (const int rx = ananAgcRx(); rx >= 0) {
                auto& ui = AetherSDR::anan::AnanUiState::instance();
                ui.setAgcAuto(rx, !ui.agcAuto[rx], ui.agcNfOffsetDb[rx]);
                applyAnanAgcAuto();
                return;
            }
            if (m_slice && m_radioModel
                && m_radioModel->autoAgcThresholdUnavailableReason(m_slice).isEmpty()) {
                const bool automatic = m_slice->automaticAgcThresholdActiveOrPending();
                m_slice->requestAgcThresholdMode(automatic
                    ? AgcThresholdMode::Manual : AgcThresholdMode::Automatic);
            }
            syncAutoAgcThreshold();
        });
        agcRow->addWidget(m_autoAgcTButton);
        vb->addLayout(agcRow);

        // ANAN-100D port: "NF+" row -- with Auto on, the AGC threshold is
        // the measured noise floor + this many dB (Thetis Auto AGC offset).
        m_agcNfRow = new QWidget;
        auto* nfRow = new QHBoxLayout(m_agcNfRow);
        nfRow->setContentsMargins(0, 0, 0, 0);
        nfRow->setSpacing(3);
        // A caption drawn as the SQL button (operator 04.11), not clickable.
        auto* nfLbl = new QPushButton(QStringLiteral("NF +"));
        nfLbl->setFixedSize(60, 20);
        AetherSDR::ButtonStyles::apply(nfLbl, "vfo.dsp.caption");
        nfLbl->setFocusPolicy(Qt::NoFocus);
        nfLbl->setAttribute(Qt::WA_TransparentForMouseEvents);
        nfLbl->setCursor(Qt::ArrowCursor);
        nfRow->addWidget(nfLbl);
        m_agcNfSlider = new GuardedSlider(Qt::Horizontal);
        m_agcNfSlider->setAccessibleName(tr("AGC threshold above the noise floor"));
        m_agcNfSlider->setRange(AetherSDR::anan::AnanUiState::kAgcNfOffsetMinDb,
                                AetherSDR::anan::AnanUiState::kAgcNfOffsetMaxDb);
        m_agcNfSlider->setValue(AetherSDR::anan::AnanUiState::kAgcNfOffsetDefaultDb);
        applyPrimarySliderStyle(m_agcNfSlider);
        nfRow->addWidget(m_agcNfSlider, 1);
        m_agcNfValueLbl = new QLabel(QStringLiteral("40 dB"));
        m_agcNfValueLbl->setStyleSheet(kLabelStyle);
        m_agcNfValueLbl->setFixedWidth(63);   // = AGC-T value (20) + spacing + Auto (40)
        m_agcNfValueLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        nfRow->addWidget(m_agcNfValueLbl);
        m_agcNfSlider->setToolTip(tr("Auto AGC: threshold = noise floor + this (dB). "
                                     "Higher = quieter noise in the pauses."));
        connect(m_agcNfSlider, &QSlider::valueChanged, this, [this](int v) {
            if (m_agcNfValueLbl)
                m_agcNfValueLbl->setText(QStringLiteral("%1 dB").arg(v));
            if (const int rx = ananAgcRx(); rx >= 0) {
                auto& ui = AetherSDR::anan::AnanUiState::instance();
                if (ui.agcNfOffsetDb[rx] != v)
                    ui.setAgcAuto(rx, ui.agcAuto[rx], v);
            }
        });
        m_agcNfRow->setVisible(false);
        vb->addWidget(m_agcNfRow);
        // Picks up changes made in the RX Control applet (same AnanUiState)
        // and the backend's receiver map.
        auto* nfPoll = new QTimer(this);
        nfPoll->setInterval(250);
        connect(nfPoll, &QTimer::timeout, this, [this] {
            if (m_agcNfRow && (ananAgcRx() >= 0 || !m_agcNfRow->isHidden()))
                syncAutoAgcThreshold();
        });
        nfPoll->start();

        // Pan row: DIV button + L + slider (with center marker) + R
        auto* panRow = new QHBoxLayout;
        panRow->setSpacing(3);
        m_divBtn = new QPushButton("DIV");
        m_divBtn->setAccessibleName("Diversity receive");
        m_divBtn->setCheckable(true);
        m_divBtn->setFixedHeight(20);
        m_divBtn->setFixedWidth(60);
        AetherSDR::ButtonStyles::apply(m_divBtn, "vfo.dsp");
        m_divBtn->setVisible(false);  // shown only on dual-SCU radios
        panRow->addWidget(m_divBtn);
        // Build 471: "Main RX" while a SPLIT receiver shares this audio.
        m_mainPanLbl = new QLabel("Main RX");
        m_mainPanLbl->setStyleSheet(kLabelStyle);
        m_mainPanLbl->setFixedWidth(46);
        m_mainPanLbl->setVisible(false);
        panRow->addWidget(m_mainPanLbl);
        auto* panL = new QLabel("L");
        panL->setStyleSheet(kLabelStyle);
        panL->setFixedWidth(10);
        panL->setAlignment(Qt::AlignCenter);
        panRow->addWidget(panL);
        m_panSlider = new CenterMarkSlider(50, Qt::Horizontal);
        m_panSlider->setRange(0, 100);
        m_panSlider->setValue(50);
        applyPrimarySliderStyle(m_panSlider);
        panRow->addWidget(m_panSlider, 1);
        auto* panR = new QLabel("R");
        panR->setStyleSheet(kLabelStyle);
        panR->setFixedWidth(10);
        panR->setAlignment(Qt::AlignCenter);
        panRow->addWidget(panR);
        vb->addLayout(panRow);

        // Build 471: the SPLIT receiver's balance, under the main one.
        m_subPanRow = new QWidget;
        {
            auto* subRow = new QHBoxLayout(m_subPanRow);
            subRow->setContentsMargins(0, 0, 0, 0);
            subRow->setSpacing(3);
            auto* subLbl = new QLabel("Sub RX");
            subLbl->setStyleSheet(kLabelStyle);
            subLbl->setFixedWidth(46);
            subRow->addWidget(subLbl);
            auto* subL = new QLabel("L");
            subL->setStyleSheet(kLabelStyle);
            subL->setFixedWidth(10);
            subL->setAlignment(Qt::AlignCenter);
            subRow->addWidget(subL);
            m_subPanSlider = new CenterMarkSlider(50, Qt::Horizontal);
            m_subPanSlider->setRange(0, 100);
            m_subPanSlider->setValue(50);
            applyPrimarySliderStyle(m_subPanSlider);
            m_subPanSlider->setToolTip("Balance of the SPLIT receiver (Sub RX) in the stereo pair.");
            m_subPanSlider->setAccessibleName("Sub RX balance");
            subRow->addWidget(m_subPanSlider, 1);
            auto* subR = new QLabel("R");
            subR->setStyleSheet(kLabelStyle);
            subR->setFixedWidth(10);
            subR->setAlignment(Qt::AlignCenter);
            subRow->addWidget(subR);
        }
        m_subPanRow->setVisible(false);
        vb->addWidget(m_subPanRow);
        connect(m_subPanSlider, &QSlider::valueChanged, this, [this](int v) {
            if (!m_updatingFromModel && m_subSlice)
                m_subSlice->setAudioPan(v);
        });

        // Audio tab tooltips
        m_muteBtn->setToolTip("Mutes this slice's audio output.");
        m_afGainSlider->setToolTip("Audio output volume for this slice.");
        m_sqlBtn->setToolTip("Squelch gate \u2014 silences audio when the signal drops below the threshold.");
        m_sqlSlider->setToolTip("Squelch threshold. Increase to require a stronger signal before audio opens.");
        m_agcCmb->setToolTip("AGC speed. Slow resists pumping on quiet bands; Fast tracks rapid signal changes.");
        m_agcTSlider->setToolTip(QString("AGC Threshold: %1").arg(m_agcTSlider->value()));
        m_panSlider->setToolTip("Pans audio between left and right channels.");

        // Accessible names set inline after each widget creation below (#870)

        // ESC (Enhanced Signal Clarity) panel — visible only when DIV is active
        m_escPanel = new QWidget;
        m_escPanel->setVisible(false);
        auto* escVbox = new QVBoxLayout(m_escPanel);
        escVbox->setContentsMargins(0, 0, 0, 2);
        escVbox->setSpacing(3);

        // ESC toggle + phase slider row
        auto* escTopRow = new QHBoxLayout;
        escTopRow->setSpacing(3);
        m_escBtn = new QPushButton("ESC");
        m_escBtn->setAccessibleName("Enhanced signal clarity");
        m_escBtn->setCheckable(true);
        m_escBtn->setFixedHeight(20);
        m_escBtn->setFixedWidth(60);
        AetherSDR::ButtonStyles::apply(m_escBtn, "vfo.dsp");
        escTopRow->addWidget(m_escBtn);
        auto* phaseLbl = new QLabel("P");
        phaseLbl->setStyleSheet(kLabelStyle);
        escTopRow->addWidget(phaseLbl);
        m_escPhaseSlider = new GuardedSlider(Qt::Horizontal);
        m_escPhaseSlider->setAccessibleName("ESC phase");
        m_escPhaseSlider->setRange(0, 72);   // 0–360° in 5° steps
        m_escPhaseSlider->setValue(0);
        applyPrimarySliderStyle(m_escPhaseSlider);
        escTopRow->addWidget(m_escPhaseSlider, 1);
        m_escPhaseLbl = new QLabel("0\u00B0");
        m_escPhaseLbl->setStyleSheet(kLabelStyle);
        m_escPhaseLbl->setFixedWidth(28);
        m_escPhaseLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        escTopRow->addWidget(m_escPhaseLbl);
        m_escPlus180Btn = new QPushButton("+180");
        m_escPlus180Btn->setAccessibleName("Add 180 degrees to ESC phase");
        m_escPlus180Btn->setToolTip("Shift ESC phase by 180\u00B0 to check the out-of-phase null. Click again to return.");
        m_escPlus180Btn->setFixedHeight(20);
        m_escPlus180Btn->setFixedWidth(40);
        AetherSDR::ButtonStyles::apply(m_escPlus180Btn, "vfo.dsp");
        escTopRow->addWidget(m_escPlus180Btn);
        escVbox->addLayout(escTopRow);

        // Gain vertical slider + polar plot row
        auto* escBodyRow = new QHBoxLayout;
        escBodyRow->setContentsMargins(10, 0, 30, 10);
        escBodyRow->setSpacing(4);

        // Gain vertical slider + label
        auto* gainCol = new QVBoxLayout;
        gainCol->setSpacing(1);
        m_escGainLbl = new QLabel("1.00");
        m_escGainLbl->setStyleSheet(kLabelStyle);
        m_escGainLbl->setAlignment(Qt::AlignHCenter);
        gainCol->addWidget(m_escGainLbl);
        m_escGainSlider = new GuardedSlider(Qt::Vertical);
        m_escGainSlider->setAccessibleName("ESC gain");
        m_escGainSlider->setRange(0, 200);   // 0.0 – 2.0
        m_escGainSlider->setValue(100);       // default 1.0
        applyPrimarySliderStyle(m_escGainSlider);
        gainCol->addWidget(m_escGainSlider, 1);
        auto* gainLbl = new QLabel("G");
        gainLbl->setStyleSheet(kLabelStyle);
        gainLbl->setAlignment(Qt::AlignHCenter);
        gainCol->addWidget(gainLbl);
        escBodyRow->addLayout(gainCol);

        // Polar plot
        escBodyRow->addStretch();
        m_phaseKnob = new PhaseKnob;
        escBodyRow->addWidget(m_phaseKnob);
        escVbox->addLayout(escBodyRow);

        // ESC meter row: stretch + "ESC:" + level bar + dBm (right-aligned)
        auto* escMeterRow = new QHBoxLayout;
        escMeterRow->setSpacing(4);
        escMeterRow->setContentsMargins(0, 0, 10, 0);
        escMeterRow->addStretch();
        m_escMeterLbl = new QLabel("ESC:");
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_escMeterLbl, "QLabel { color: {{color.accent}}; font-size: 11px; font-family: monospace; }");
        escMeterRow->addWidget(m_escMeterLbl);
        m_escMeterBar = new LevelBar(m_escLevelDbm);
        m_escMeterBar->setObjectName(QLatin1String(kLevelBarObjectName));
        m_escMeterBar->setFixedHeight(8);
        m_escMeterBar->setFixedWidth(60);
        escMeterRow->addWidget(m_escMeterBar);
        m_escDbmLbl = new QLabel("--- dBm");
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_escDbmLbl, "QLabel { color: {{color.accent}}; font-size: 11px; font-family: monospace; }");
        m_escDbmLbl->setAlignment(Qt::AlignRight);
        escMeterRow->addWidget(m_escDbmLbl);
        escVbox->addLayout(escMeterRow);

        vb->addWidget(m_escPanel);

        // ── Audio tab connects (all widgets now created) ──
        connect(m_afGainSlider, &QSlider::valueChanged, this, [this, afVal](int v) {
            afVal->setText(QString::number(v));
            if (!m_updatingFromModel) {
                AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
                if (m_slice) m_slice->setAudioGain(v);
                emit afGainChanged(v);
            }
        });
        connect(m_muteBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_slice) {
                AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
                m_slice->setAudioMute(on);
            }
            applyAudioIcon(m_muteBtn, AudioIcon::Speaker, on, 16);
            applyAudioIcon(m_tabBtns[0], AudioIcon::Speaker, on, 16, QColor(kTabLblColor));
            if (!m_updatingFromModel) emit audioMuteToggled(on);  // (#1560)
        });
        // SQL button: when wired to an RxApplet (the normal case in
        // MainWindow), delegate the 3-way mode cycle to RxApplet so both
        // UIs share Off / Manual / Auto state.  Standalone fallback
        // (no RxApplet — e.g. tests) keeps the original 2-state toggle.
        // syncSqlVisuals turns off Qt's built-in checkable behavior while
        // this VFO mirrors the side RX applet, so this handler can drive the
        // cycle explicitly.
        connect(m_sqlBtn, &QPushButton::clicked, this, [this]() {
            if (m_rxApplet && m_slice && !m_slice->isActive()) {
                emit sliceActivationRequested(m_slice->sliceId());
            }
            if (mirrorsRxAppletSql()) {
                m_rxApplet->cycleSqlModeExternal();
            } else if (m_slice && m_slice->externalReceiveReplacementActive()) {
                cycleStandaloneSqlMode();
            } else if (!m_updatingFromModel && m_slice) {
                m_slice->setManualSquelch(m_sqlBtn->isChecked(),
                                          clampManualSqlLevel(m_sqlSlider->value()));
            }
        });
        connect(m_sqlSlider, &QSlider::valueChanged, this, [this](int v) {
            if (m_sqlValueLbl) m_sqlValueLbl->setText(QString::number(v));
            if (m_updatingFromModel) return;
            if (m_rxApplet && m_slice && !m_slice->isActive()) {
                emit sliceActivationRequested(m_slice->sliceId());
            }
            if (mirrorsRxAppletSql()) {
                // Routes through RxApplet's Manual/Auto branching so the
                // manual cache, AppSettings persistence, and spectrum-side
                // margin broadcast all happen exactly once and in one place.
                m_rxApplet->setSqlSliderValueExternal(v);
            } else if (m_slice && m_slice->externalReceiveReplacementActive()
                       && standaloneSqlMode() == LocalSqlMode::Auto) {
                setAutoSqlMarginDb(v);
            } else if (m_slice) {
                m_slice->setManualSquelch(m_sqlBtn->isChecked(),
                                          clampManualSqlLevel(v));
            }
        });
        connect(m_agcCmb, &QComboBox::currentTextChanged, this, [this](const QString& text) {
            if (!m_updatingFromModel && m_slice && currentAgcModeAvailable(m_agcCmb)) {
                QString mode = text.toLower();
                if (mode == "off") mode = "off";
                else if (mode == "slow") mode = "slow";
                else if (mode == "med") mode = "med";
                else if (mode == "fast") mode = "fast";
                m_slice->setAgcMode(mode);
            }
        });
        connect(m_agcTSlider, &QSlider::valueChanged, this, [this](int v) {
            if (m_agcValueLbl) m_agcValueLbl->setText(QString::number(v));
            const bool agcOff = m_slice && (m_slice->receiveAgcMode() == "off");
            m_agcTSlider->setToolTip(agcOff
                ? QString("AGC Off Level: %1 dB").arg(v)
                : QString("AGC Threshold: %1 dB").arg(v));
            if (!m_updatingFromModel && m_slice && m_agcTSlider->isEnabled()) {
                if (agcOff) m_slice->setAgcOffLevel(v);
                else m_slice->setAgcThreshold(v);
            }
        });
        connect(m_panSlider, &QSlider::valueChanged, this, [this](int v) {
            if (!m_updatingFromModel && m_slice) {
                AetherSDR::SplitAudioOperatorEdit op;  // #2242: operator-origin
                m_slice->setAudioPan(v);
            }
            if (!m_updatingFromModel) emit rxPanChanged(v);  // (#1460)
        });
        connect(m_divBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_slice)
                m_slice->setDiversity(on);
            syncEscPanelVisibility();
        });
        connect(m_escBtn, &QPushButton::toggled, this, [this](bool on) {
            if (!m_updatingFromModel && m_slice)
                m_slice->setEscEnabled(on);
        });
        connect(m_escPhaseSlider, &QSlider::valueChanged, this, [this](int v) {
            int deg = v * 5;  // 5° steps
            float rad = deg * static_cast<float>(M_PI) / 180.0f;
            m_escPhaseLbl->setText(QString::number(deg) + QChar(0x00B0));
            m_phaseKnob->setPhase(rad);
            if (!m_updatingFromModel && m_slice)
                m_slice->setEscPhaseShift(rad);
        });
        // +180 momentary: integer-domain mod keeps two-press round-trip exact.
        connect(m_escPlus180Btn, &QPushButton::clicked, this, [this]() {
            if (m_updatingFromModel || !m_slice) return;
            constexpr int kStepsPer180 = 36;   // 180° / 5°
            constexpr int kStepsPerFull = 72;  // 360° / 5°
            const int v = (m_escPhaseSlider->value() + kStepsPer180) % kStepsPerFull;
            m_escPhaseSlider->setValue(v);
        });
        connect(m_escGainSlider, &QSlider::valueChanged, this, [this](int v) {
            float gain = v / 100.0f;
            m_escGainLbl->setText(QString::number(gain, 'f', 2));
            m_phaseKnob->setGain(gain);
            if (!m_updatingFromModel && m_slice)
                m_slice->setEscGain(gain);
        });
        // Click-to-adjust on the polar display.  The knob emits the
        // un-quantized radian/gain; we mirror it into the slider (which
        // quantizes to 5° / 0.01 steps) and push the raw value to the
        // model.  Slider signals are blocked so the slider lambdas above
        // don't bounce back into setPhase/setGain.
        connect(m_phaseKnob, &PhaseKnob::phaseChanged, this, [this](float rad) {
            if (m_updatingFromModel) return;
            int deg = static_cast<int>(std::lround(rad * 180.0f / static_cast<float>(M_PI))) % 360;
            if (deg < 0) deg += 360;
            {
                QSignalBlocker sb(m_escPhaseSlider);
                m_escPhaseSlider->setValue(deg / 5);
            }
            m_escPhaseLbl->setText(QString::number(deg) + QChar(0x00B0));
            if (m_slice) m_slice->setEscPhaseShift(rad);
        });
        connect(m_phaseKnob, &PhaseKnob::gainChanged, this, [this](float gain) {
            if (m_updatingFromModel) return;
            {
                QSignalBlocker sb(m_escGainSlider);
                m_escGainSlider->setValue(static_cast<int>(std::lround(gain * 100.0f)));
            }
            m_escGainLbl->setText(QString::number(gain, 'f', 2));
            if (m_slice) m_slice->setEscGain(gain);
        });

        m_tabStack->addWidget(m_audioTab);
    }

    // Tab 1: DSP — 4-column grid + RTTY Mark/Shift (mode-dependent)
    {
        auto* dspTab = new QWidget;
        auto* dspVb = new QVBoxLayout(dspTab);
        dspVb->setContentsMargins(2, 2, 2, 2);
        dspVb->setSpacing(3);

        m_dspGrid = new QGridLayout;
        m_dspGrid->setSpacing(3);

        auto makeDsp = [&](const QString& text) {
            auto* b = new QPushButton(text);
            b->setCheckable(true);
            b->setFixedHeight(26);
            AetherSDR::ButtonStyles::apply(b, "vfo.dsp");
            // A STABLE id, not just an accessible name. These already carry
            // accessible names, which is what a screen reader needs — but the
            // automation bridge addresses controls by objectName first, and a
            // name written as prose ("Auto notch filter") is not a contract:
            // rewording it for clarity would silently break every script that
            // drove it. A control that cannot be addressed cannot be certified
            // (CERTIFICATION.md 1.29), and these are exactly the toggles that
            // sent `slice dsp` around the problem instead of closing it.
            b->setObjectName(QStringLiteral("dsp%1Btn").arg(text));
            return b;
        };

        m_nrBtn   = makeDsp("NR");
        m_nrBtn->setAccessibleName("Noise reduction");
        m_nbBtn   = makeDsp("NB");
        m_nbBtn->setAccessibleName("Noise blanker");
        m_anfBtn  = makeDsp("ANF");
        m_anfBtn->setAccessibleName("Auto notch filter");
        m_apfBtn  = makeDsp("APF");
        m_apfBtn->setAccessibleName("CW audio peaking filter");
        m_nrlBtn  = makeDsp("NRL");
        m_nrlBtn->setAccessibleName("Leaky LMS noise reduction");
        m_nrsBtn  = makeDsp("NRS");
        m_nrsBtn->setAccessibleName("Spectral subtraction");
        m_rnnBtn  = makeDsp("RNN");
        m_rnnBtn->setAccessibleName("RNN noise reduction");
        m_nrfBtn  = makeDsp("NRF");
        m_nrfBtn->setAccessibleName("Spectral noise filter");
        m_anflBtn = makeDsp("ANFL");
        m_anflBtn->setAccessibleName("LMS notch filter");
        m_anftBtn = makeDsp("ANFT");
        m_anftBtn->setAccessibleName("FFT notch filter");
        m_mnBtn   = makeDsp("MN");
        m_mnBtn->setAccessibleName("Manual notch filter");
        m_mnBtn->hide();   // shown only on a radio that claims hasManualNotch
        m_apfBtn->hide();  // only visible in CW mode

        // Client-side AetherDSP launcher — same kDspToggle styling and
        // single-cell width as the radio-side toggles, but non-checkable.
        // Placed by relayoutDspGrid() at the end of the radio-side toggle list.
        m_aetherDspBtn = new QPushButton("AetherRX");
        m_aetherDspBtn->setObjectName("aetherDspBtn");
        m_aetherDspBtn->setCheckable(false);
        m_aetherDspBtn->setFixedHeight(26);
        AetherSDR::ButtonStyles::apply(m_aetherDspBtn, "vfo.dsp");
        m_aetherDspBtn->setAccessibleName("AetherRX");
        m_aetherDspBtn->setToolTip("Open AetherRX — the receive chain: noise reduction, gate, EQ, compressor, tube, voice processor, output");
        connect(m_aetherDspBtn, &QPushButton::clicked, this,
                &VfoWidget::aetherDspRequested);

        // AetherTX launcher — opens the transmit chain window. Placed by
        // relayoutDspGrid() beside AetherRX, always at the same width.
        m_aetherVoiceBtn = new QPushButton("AetherTX");
        m_aetherVoiceBtn->setObjectName("aetherVoiceBtn");
        m_aetherVoiceBtn->setCheckable(false);
        m_aetherVoiceBtn->setFixedHeight(26);
        AetherSDR::ButtonStyles::apply(m_aetherVoiceBtn, "vfo.dsp");
        m_aetherVoiceBtn->setAccessibleName("AetherTX");
        m_aetherVoiceBtn->setToolTip("Open AetherTX — the transmit chain: gate, EQ, compressor, de-esser, tube, voice processor, reverb, output");
        connect(m_aetherVoiceBtn, &QPushButton::clicked, this,
                &VfoWidget::aetherVoiceRequested);

        // The pair share one row container so they can split whatever width
        // the toggles leave on their row -- three cells as readily as four or
        // two -- with no empty cell at the end. Same gap between them as the
        // grid keeps between its cells.
        m_aetherLauncherRow = new QWidget;
        auto* launcherBox = new QHBoxLayout(m_aetherLauncherRow);
        launcherBox->setContentsMargins(0, 0, 0, 0);
        launcherBox->setSpacing(m_dspGrid->spacing());
        launcherBox->addWidget(m_aetherDspBtn, 1);
        launcherBox->addWidget(m_aetherVoiceBtn, 1);

        // Radio-side DSP buttons only \u2014 client-side modules (NR2 / NR4 /
        // MNR / BNR / DFNR / RN2 / NNR) live in the spectrum overlay menu and
        // the AetherDSP applet; users toggle them there to keep the VFO
        // grid focused on what the radio supplies.  4-column layout:
        m_dspGrid->addWidget(m_nrBtn,   0, 0);
        m_dspGrid->addWidget(m_nbBtn,   0, 1);
        m_dspGrid->addWidget(m_anfBtn,  0, 2);
        m_dspGrid->addWidget(m_apfBtn,  0, 3);
        m_dspGrid->addWidget(m_nrlBtn,  1, 0);
        m_dspGrid->addWidget(m_nrsBtn,  1, 1);
        m_dspGrid->addWidget(m_rnnBtn,  1, 2);
        m_dspGrid->addWidget(m_nrfBtn,  1, 3);
        m_dspGrid->addWidget(m_anflBtn, 2, 0);
        m_dspGrid->addWidget(m_anftBtn, 2, 1);
        m_dspGrid->addWidget(m_mnBtn,   2, 2);
        dspVb->addLayout(m_dspGrid);

        auto* resetRow = new QHBoxLayout;
        resetRow->setSpacing(3);
        auto* resetLabel = new QLabel(tr("Parameters:"));
        resetRow->addWidget(resetLabel);
        m_dspResetTarget = new GuardedComboBox;
        m_dspResetTarget->setObjectName(QStringLiteral("dspParameterResetTarget"));
        m_dspResetTarget->setAccessibleName(tr("DSP parameter reset target"));
        resetLabel->setBuddy(m_dspResetTarget);
        using ResetTarget = DspParameterResetTarget;
        const QList<QPair<QString, ResetTarget>> resetTargets = {
            {tr("All"), ResetTarget::All}, {QStringLiteral("NR"), ResetTarget::Nr},
            {QStringLiteral("ANF"), ResetTarget::Anf}, {QStringLiteral("NRL"), ResetTarget::Nrl},
            {QStringLiteral("ANFL"), ResetTarget::Anfl}, {QStringLiteral("NRF"), ResetTarget::Nrf},
            {QStringLiteral("NRS"), ResetTarget::Nrs}, {QStringLiteral("ANFT"), ResetTarget::Anft}};
        for (const auto& [label, target] : resetTargets) {
            m_dspResetTarget->addItem(label, static_cast<int>(target));
        }
        resetRow->addWidget(m_dspResetTarget, 1);
        m_dspResetButton = new QPushButton(tr("Reset"));
        m_dspResetButton->setObjectName(QStringLiteral("dspParameterResetButton"));
        m_dspResetButton->setAccessibleName(tr("Reset DSP parameters"));
        m_dspResetButton->setFixedHeight(22);
        m_dspResetTarget->setFixedHeight(22);
        const QString resetStyle = QStringLiteral(
            "QPushButton, QComboBox { background: {{color.canon.control}};"
            "color: {{color.canon.cyan}}; border: 1px solid {{color.canon.lineHi}};"
            "border-radius: 3px; padding: 1px 4px; }"
            "QPushButton:hover, QComboBox:hover { background: {{color.canon.nested}};"
            "color: {{color.canon.aqua}}; }"
            "QPushButton:disabled { color: {{color.canon.muted}}; }"
            "QPushButton:focus, QComboBox:focus { border-color: {{color.canon.cyan}}; }");
        ThemeManager::instance().applyStyleSheet(m_dspResetTarget, resetStyle);
        ThemeManager::instance().applyStyleSheet(m_dspResetButton, resetStyle);
        ThemeManager::instance().applyStyleSheet(resetLabel,
            QStringLiteral("QLabel { color: {{color.canon.muted}}; }"));
        resetRow->addWidget(m_dspResetButton);
        dspVb->addLayout(resetRow);
        connect(m_dspResetTarget, &QComboBox::currentIndexChanged,
                this, [this] {
            m_dspResetIntentArmed = false;
            updateDspParameterResetControls();
        });
        connect(m_dspResetButton, &QPushButton::pressed, this, [this] {
            m_dspResetIntentArmed = false;
            const std::optional<DspParameterResetTarget> target =
                dspParameterResetTarget(m_dspResetTarget->currentIndex());
            if (!target) {
                return;
            }
            m_dspResetIntentRadio = m_radioModel;
            m_dspResetIntentSlice = m_dspResetSlice;
            m_dspResetIntentTarget = *target;
            m_dspResetSession = m_radioModel ? m_radioModel->receiveControlSession() : 0;
            m_dspResetIntentArmed = true;
        });
        connect(m_dspResetButton, &QPushButton::clicked, this, [this] {
            const bool armed = std::exchange(m_dspResetIntentArmed, false);
            const std::optional<DspParameterResetTarget> target =
                dspParameterResetTarget(m_dspResetTarget->currentIndex());
            if (armed && target && m_dspResetIntentRadio && m_dspResetIntentRadio == m_radioModel
                && m_dspResetIntentSlice == m_dspResetSlice
                && m_dspResetIntentTarget == *target) {
                m_dspResetIntentRadio->requestDspParameterReset(m_dspResetIntentSlice.data(),
                    m_dspResetSession, m_dspResetIntentTarget);
            }
            updateDspParameterResetControls();
        });
        updateDspParameterResetControls();

        // Shared DSP-level row — one slider that re-targets based on which
        // leveled DSP is most recently turned on.  Hidden when the active
        // target is None (no leveled DSP on, or only RNN / ANFT / APF on).
        {
            m_dspLevelRow = new QWidget;
            auto* lvlHb = new QHBoxLayout(m_dspLevelRow);
            lvlHb->setContentsMargins(0, 4, 0, 0);
            lvlHb->setSpacing(4);

            m_dspLevelLabel = new QLabel("NR");
            AetherSDR::ThemeManager::instance().applyStyleSheet(m_dspLevelLabel, "QLabel { color: {{color.text.primary}}; font-size: 13px; font-weight: bold;"
                "  min-width: 40px; }");
            m_dspLevelLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            lvlHb->addWidget(m_dspLevelLabel);

            m_dspLevelSlider = new GuardedSlider(Qt::Horizontal);
            m_dspLevelSlider->setObjectName(QStringLiteral("dspLevelSlider"));
            m_dspLevelSlider->setRange(0, 100);
            applyPrimarySliderStyle(m_dspLevelSlider);
            lvlHb->addWidget(m_dspLevelSlider, 1);

            m_dspLevelValue = new QLabel("0");
            AetherSDR::ThemeManager::instance().applyStyleSheet(m_dspLevelValue, "QLabel { color: {{color.text.primary}}; font-size: 10px; min-width: 24px;"
                "  padding-right: 4px; }");
            m_dspLevelValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            lvlHb->addWidget(m_dspLevelValue);

            connect(m_dspLevelSlider, &QSlider::valueChanged, this, [this](int v) {
                m_dspLevelValue->setText(QString::number(v));
                if (m_updatingFromModel || !m_slice) return;
                switch (m_dspLevelTarget) {
                    case LvlNR:   m_slice->setNrLevel(v);   break;
                    case LvlNB:   m_slice->setNbLevel(v);   break;
                    case LvlAnf:  m_slice->setAnfLevel(v);  break;
                    case LvlNrl:  m_slice->setNrlLevel(v);  break;
                    case LvlNrs:  m_slice->setNrsLevel(v);  break;
                    case LvlNrf:  m_slice->setNrfLevel(v);  break;
                    case LvlAnfl: m_slice->setAnflLevel(v); break;
                    case LvlMn:   m_slice->setMnLevel(v);   break;
                    case LvlNone: break;
                }
            });

            // A readback above the request ceiling leaves the thumb at the
            // endpoint. Explicit activation must still request that endpoint.
            const auto requestNrsEndpoint = [this] {
                if (!m_updatingFromModel && m_slice && m_dspLevelTarget == LvlNrs
                    && m_slice->nrsLevel() > m_slice->nrsLevelMaximum()
                    && m_dspLevelSlider->sliderPosition() == m_slice->nrsLevelMaximum()) {
                    m_slice->setNrsLevel(m_slice->nrsLevelMaximum());
                }
            };
            connect(m_dspLevelSlider, &QSlider::actionTriggered, this, requestNrsEndpoint);
            connect(m_dspLevelSlider, &QSlider::sliderReleased, this, requestNrsEndpoint);

            // Keep the panel compact when no leveled DSP is active. The row
            // appears only when it has a real target; setDspLevelTarget()
            // refits the flag after each visibility transition.
            m_dspLevelRow->hide();
            dspVb->addWidget(m_dspLevelRow);
        }

        // DSP button tooltips
        m_nrBtn->setToolTip("Radio-side noise reduction \u2014 attenuates uncorrelated background noise.");
        m_nbBtn->setToolTip("Noise blanker \u2014 detects and removes fast impulse noise from sparks and switching sources. "
                            "Where this host runs the blanker, clicking again selects NB2, which reconstructs the blanked window instead of silencing it.");
        m_anfBtn->setToolTip("Auto notch filter \u2014 detects and cancels persistent unwanted tones.");
        m_apfBtn->setToolTip("CW audio peaking filter \u2014 narrows the audio passband around the CW pitch frequency to improve S/N.");
        m_nrlBtn->setToolTip("Leaky LMS adaptive filter \u2014 preserves correlated signals while removing uncorrelated noise. Best for daily SSB/CW.");
        m_nrsBtn->setToolTip("Spectral subtraction with voice activity detection \u2014 cuts noise most aggressively between words.");
        m_rnnBtn->setToolTip("Deep-learning recurrent neural network \u2014 separates speech from complex noise. Best at low SNR.");
        m_nrfBtn->setToolTip("Spectral subtraction filter \u2014 computes speech/noise probability per frequency bin to remove steady noise.");
        m_anflBtn->setToolTip("Leaky LMS notch filter \u2014 removes steady tones such as power-line hum or carriers.");
        m_anftBtn->setToolTip("FFT-based notch filter \u2014 removes up to five persistent tones from transformers or power supplies.");
        m_mnBtn->setToolTip("Manual notch \u2014 the radio's own single notch. The level slider moves it "
                            "across the passband; it is a POSITION, not a depth.");

        // DSP button accessible names (#870)
        // Accessible names set inline after each widget creation below (#870)

        // APF level slider (hidden unless CW mode)
        {
            m_apfContainer = new QWidget;
            auto* apfVb = new QHBoxLayout(m_apfContainer);
            apfVb->setContentsMargins(0, 2, 0, 0);
            apfVb->setSpacing(3);

            auto* lbl = new QLabel("APF");
            lbl->setStyleSheet(kLabelStyle);
            lbl->setFixedWidth(26);
            apfVb->addWidget(lbl);
            m_apfSlider = new GuardedSlider(Qt::Horizontal);
            m_apfSlider->setAccessibleName("APF bandwidth");
            m_apfSlider->setAccessibleDescription("CW audio peaking filter bandwidth. Enabled when APF is on in the DSP grid.");
            m_apfSlider->setRange(0, 100);
            m_apfSlider->setValue(50);
            applyPrimarySliderStyle(m_apfSlider);
            m_apfSlider->setToolTip("Adjusts APF bandwidth. Higher values narrow the peak for better CW selectivity. Enabled when APF is on in the DSP grid.");
            apfVb->addWidget(m_apfSlider, 1);
            m_apfValueLbl = new QLabel("50");
            m_apfValueLbl->setStyleSheet(kLabelStyle);
            m_apfValueLbl->setFixedWidth(20);
            m_apfValueLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            apfVb->addWidget(m_apfValueLbl);

            connect(m_apfSlider, &QSlider::valueChanged, this, [this](int v) {
                m_apfValueLbl->setText(QString::number(v));
                if (!m_updatingFromModel && m_slice) m_slice->setApfLevel(v);
            });

            // Level is only reachable while the filter is engaged — same rule
            // as every other DSP parameter. Kept VISIBLE (disabled) in CW so
            // the control stays discoverable; hiding it was how operators
            // ended up dragging a live slider into a disengaged filter (#4658).
            m_apfContainer->setEnabled(false);
            m_apfContainer->hide();
            dspVb->addWidget(m_apfContainer);
        }

        // NB2 fill mode — what WDSP's second blanker puts in the window it
        // blanked. Its own row rather than a cell in the toggle grid, because it
        // is a choice among five and not a switch, and it appears only while NB2
        // is the running blanker: the same rule the shared level row follows, for
        // the same reason. On a radio whose blanker is its own firmware it never
        // appears at all, since NB2 is not reachable there.
        {
            m_nbFillContainer = new QWidget;
            auto* fillHb = new QHBoxLayout(m_nbFillContainer);
            fillHb->setContentsMargins(0, 2, 0, 0);
            fillHb->setSpacing(3);

            // Styled through ThemeManager rather than a bare setStyleSheet, as
            // the shared level row's label is: the colour comes from a token
            // instead of a literal, and the colour ratchet counts call sites, so
            // a new one would raise the count whatever colour it carried.
            auto* lbl = new QLabel("NB2");
            AetherSDR::ThemeManager::instance().applyStyleSheet(lbl,
                "QLabel { color: {{color.text.primary}}; font-size: 13px;"
                "  font-weight: bold; min-width: 26px; }");
            lbl->setFixedWidth(26);
            fillHb->addWidget(lbl);

            m_nbFillCombo = new GuardedComboBox;
            // Addressable by the automation bridge, like the DSP toggles: a
            // control the bridge cannot name is a control no script can prove.
            m_nbFillCombo->setObjectName(QStringLiteral("dspNB2FillCombo"));
            m_nbFillCombo->setAccessibleName("NB2 fill");
            m_nbFillCombo->setAccessibleDescription(
                "What the second noise blanker puts in the window it blanked.");
            m_nbFillCombo->setFixedHeight(26);
            // Order and index ARE WDSP's mode numbering — see
            // AetherSDR::NoiseBlankerFill — so the index is the value and there
            // is no table here to fall out of step with the engine.
            m_nbFillCombo->addItems({"Zero", "Sample hold", "Mean hold",
                                     "Hold sample", "Interpolate"});
            AetherSDR::applyComboStyle(m_nbFillCombo);
            m_nbFillCombo->setToolTip(
                "NB2 fill — Zero blanks the impulse to silence, as NB does. "
                "The others reconstruct the blanked window from the samples "
                "either side, which sounds better when the impulse lands on a "
                "signal and worse when the noise is dense.");
            fillHb->addWidget(m_nbFillCombo, 1);

            connect(m_nbFillCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [this](int index) {
                if (m_updatingFromModel || !m_slice
                    || !AetherSDR::isValidNoiseBlankerFill(index)) {
                    return;
                }
                m_slice->setNbFill(static_cast<AetherSDR::NoiseBlankerFill>(index));
            });

            m_nbFillContainer->hide();
            dspVb->addWidget(m_nbFillContainer);
        }

        // RTTY Mark/Shift controls (hidden unless RTTY mode)
        {
            static const QString kStepLabelStyle =
                "QLabel { font-size: 10px; background: #0a0a18; border: 1px solid #1e2e3e; "
                "border-radius: 3px; padding: 0px 2px; color: #c8d8e8; }";
            static const QString kDimLabel =
                "QLabel { background: transparent; border: none; "
                "color: #6888a0; font-size: 10px; font-weight: bold; }";

            m_rttyContainer = new QWidget;
            auto* rvb = new QVBoxLayout(m_rttyContainer);
            rvb->setContentsMargins(0, 2, 0, 0);
            rvb->setSpacing(2);

            // Row 3: labels "Mark" and "Shift" side by side, centered
            {
                auto* lblRow = new QHBoxLayout;
                lblRow->setContentsMargins(0, 0, 0, 0);
                lblRow->setSpacing(4);
                auto* markLbl = new QLabel("Mark");
                markLbl->setStyleSheet(kDimLabel);
                markLbl->setAlignment(Qt::AlignCenter);
                lblRow->addWidget(markLbl, 1);
                auto* shiftLbl = new QLabel("Space");
                shiftLbl->setStyleSheet(kDimLabel);
                shiftLbl->setAlignment(Qt::AlignCenter);
                lblRow->addWidget(shiftLbl, 1);
                rvb->addLayout(lblRow);
            }

            // Row 4: both step selectors side by side
            {
                auto* selRow = new QHBoxLayout;
                selRow->setContentsMargins(0, 0, 0, 0);
                selRow->setSpacing(4);

                static constexpr int MARK_STEP = 25;
                static constexpr int SHIFT_STEP = 5;

                // Mark selector: ◀ 2125 ▶
                auto* markMinus = new TriBtn(TriBtn::Left);
                selRow->addWidget(markMinus);
                m_markLabel = new ScrollableLabel("2125");
                m_markLabel->setAlignment(Qt::AlignCenter);
                m_markLabel->setStyleSheet(kStepLabelStyle);
                selRow->addWidget(m_markLabel, 1);
                auto* markPlus = new TriBtn(TriBtn::Right);
                selRow->addWidget(markPlus);

                auto markDown = [this] {
                    if (m_slice) m_slice->setRttyMark(m_slice->rttyMark() - MARK_STEP);
                };
                auto markUp = [this] {
                    if (m_slice) m_slice->setRttyMark(m_slice->rttyMark() + MARK_STEP);
                };
                connect(markMinus, &QPushButton::clicked, this, markDown);
                connect(markPlus, &QPushButton::clicked, this, markUp);
                connect(m_markLabel, &ScrollableLabel::scrolled, this,
                        [markUp, markDown](int dir) { if (dir > 0) markUp(); else markDown(); });

                selRow->addSpacing(4);

                // Space selector: ◀ 170 ▶
                auto* shiftMinus = new TriBtn(TriBtn::Left);
                selRow->addWidget(shiftMinus);
                m_shiftLabel = new ScrollableLabel("170");
                m_shiftLabel->setAlignment(Qt::AlignCenter);
                m_shiftLabel->setStyleSheet(kStepLabelStyle);
                selRow->addWidget(m_shiftLabel, 1);
                auto* shiftPlus = new TriBtn(TriBtn::Right);
                selRow->addWidget(shiftPlus);

                auto shiftDown = [this] {
                    if (m_slice) m_slice->setRttyShift(m_slice->rttyShift() - SHIFT_STEP);
                };
                auto shiftUp = [this] {
                    if (m_slice) m_slice->setRttyShift(m_slice->rttyShift() + SHIFT_STEP);
                };
                connect(shiftMinus, &QPushButton::clicked, this, shiftDown);
                connect(shiftPlus, &QPushButton::clicked, this, shiftUp);
                connect(m_shiftLabel, &ScrollableLabel::scrolled, this,
                        [shiftUp, shiftDown](int dir) { if (dir > 0) shiftUp(); else shiftDown(); });

                rvb->addLayout(selRow);
            }

            m_rttyContainer->hide();
            dspVb->addWidget(m_rttyContainer);
        }

        // DIG offset control (hidden unless DIGL/DIGU mode)
        // The offset centers the filter passband for widths < 3000 Hz.
        // Double-click the value to enter directly; arrows step by 10 Hz;
        // scroll wheel also steps. (fw v1.4.0.0)
        {
            static const QString kStepLabelStyle2 =
                "QLabel { font-size: 10px; background: #0a0a18; border: 1px solid #1e2e3e; "
                "border-radius: 3px; padding: 0px 2px; color: #c8d8e8; }";
            static const QString kDimLabel2 =
                "QLabel { background: transparent; border: none; "
                "color: #6888a0; font-size: 10px; font-weight: bold; }";

            m_digContainer = new QWidget;
            auto* dvb = new QVBoxLayout(m_digContainer);
            dvb->setContentsMargins(0, 2, 0, 0);
            dvb->setSpacing(2);

            auto* lbl = new QLabel("Offset");
            lbl->setStyleSheet(kDimLabel2);
            lbl->setAlignment(Qt::AlignCenter);
            dvb->addWidget(lbl);

            auto* row = new QHBoxLayout;
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(0);

            auto* minus = new TriBtn(TriBtn::Left);
            row->addWidget(minus);

            // Stacked widget: label (normal) / line edit (direct entry)
            m_digOffsetStack = new QStackedWidget;
            m_digOffsetStack->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

            m_digOffsetLabel = new ScrollableLabel("2210");
            m_digOffsetLabel->setAlignment(Qt::AlignCenter);
            m_digOffsetLabel->setStyleSheet(kStepLabelStyle2);
            m_digOffsetLabel->setCursor(Qt::ArrowCursor);
            m_digOffsetLabel->setToolTip("Double-click to enter offset directly");
            m_digOffsetStack->addWidget(m_digOffsetLabel);  // index 0

            m_digOffsetEdit = new QLineEdit;
            m_digOffsetEdit->setAlignment(Qt::AlignCenter);
            AetherSDR::ThemeManager::instance().applyStyleSheet(m_digOffsetEdit, "QLineEdit { font-size: 10px; background: {{color.background.0}}; border: 1px solid {{color.accent}}; "
                "border-radius: 3px; padding: 0px 2px; color: #00e5ff; }");
            m_digOffsetStack->addWidget(m_digOffsetEdit);   // index 1

            row->addWidget(m_digOffsetStack, 1);

            auto* plus = new TriBtn(TriBtn::Right);
            row->addWidget(plus);
            dvb->addLayout(row);

            // Helper to apply a validated offset value
            auto applyOffset = [this](int hz) {
                if (!m_slice) return;
                hz = qBound(0, hz, 10000);
                if (m_slice->mode() == "DIGL")
                    m_slice->setDiglOffset(hz);
                else
                    m_slice->setDiguOffset(hz);
                // Re-apply the current filter so the passband repositions
                // immediately around the new offset without requiring a preset click.
                // In wide mode (>=3000 Hz) lo/hi are anchored at ±95, so recover
                // the preset width from the anchored edge, not the span.
                int curLo = m_slice->filterLow();
                int curHi = m_slice->filterHigh();
                int width;
                if (m_slice->mode() == "DIGL")
                    width = (curHi == -95 && curLo <= -3000) ? -curLo : curHi - curLo;
                else
                    width = (curLo == 95 && curHi >= 3000) ? curHi : curHi - curLo;
                applyFilterPreset(width);
            };

            static constexpr int DIG_STEP = 10;
            connect(minus, &QPushButton::clicked, this, [this, applyOffset] {
                if (!m_slice) return;
                int cur = (m_slice->mode() == "DIGL")
                    ? m_slice->diglOffset() : m_slice->diguOffset();
                applyOffset(cur - DIG_STEP);
            });
            connect(plus, &QPushButton::clicked, this, [this, applyOffset] {
                if (!m_slice) return;
                int cur = (m_slice->mode() == "DIGL")
                    ? m_slice->diglOffset() : m_slice->diguOffset();
                applyOffset(cur + DIG_STEP);
            });
            connect(m_digOffsetLabel, &ScrollableLabel::scrolled, this,
                    [this, applyOffset](int dir) {
                if (!m_slice) return;
                int cur = (m_slice->mode() == "DIGL")
                    ? m_slice->diglOffset() : m_slice->diguOffset();
                applyOffset(cur + dir * DIG_STEP);
            });

            // Double-click label → switch to inline edit
            m_digOffsetLabel->installEventFilter(this);

            // Commit edit on Enter or focus loss.
            // Guard against double-fire: returnPressed switches stack to index 0,
            // which removes focus and triggers editingFinished a second time.
            auto commitEdit = [this, applyOffset] {
                if (m_digOffsetStack->currentIndex() != 1) return;
                m_digOffsetStack->setCurrentIndex(0);
                bool ok;
                int hz = m_digOffsetEdit->text().toInt(&ok);
                if (ok) applyOffset(hz);
            };
            connect(m_digOffsetEdit, &QLineEdit::returnPressed, this, commitEdit);
            connect(m_digOffsetEdit, &QLineEdit::editingFinished, this, commitEdit);

            m_digContainer->hide();
            dspVb->addWidget(m_digContainer);
        }

        // FM-family OPT controls. DSTR uses the DFM RF chain and therefore
        // shares the duplex-offset controls, but it does not use CTCSS.
        {
            // kDirBtn: in the button-style catalogue (ButtonStyles.cpp), "vfo.offset" -- build 774.
            // kRevBtn: in the button-style catalogue (ButtonStyles.cpp), "vfo.rev" -- build 774.

            m_fmContainer = new QWidget;
            m_fmContainer->setObjectName("vfoFmDuplexContainer");
            m_fmLayout = new QVBoxLayout(m_fmContainer);
            m_fmLayout->setContentsMargins(0, 0, 0, 0);
            m_fmLayout->setSpacing(2);

            // Tone mode + tone value on one row
            m_fmToneContainer = new QWidget;
            m_fmToneContainer->setObjectName("vfoFmToneContainer");
            auto* toneRow = new QHBoxLayout(m_fmToneContainer);
            toneRow->setContentsMargins(0, 0, 0, 0);
            toneRow->setSpacing(2);
            m_fmToneModeCmb = new GuardedComboBox;
            m_fmToneModeCmb->setAccessibleName("FM tone mode");
            m_fmToneModeCmb->addItem("Off", QString("off"));
            m_fmToneModeCmb->addItem("CTCSS TX", QString("ctcss_tx"));
            AetherSDR::applyComboStyle(m_fmToneModeCmb);
            toneRow->addWidget(m_fmToneModeCmb, 1);

            // Tone value — from core/CtcssTones.h, the same table the RX
            // applet's dropdown and the automation bridge's `slice tone`
            // validation use. This list used to be a third hand-typed copy of
            // the same 50 doubles; the values agreed, which is exactly how a
            // copy survives long enough to stop agreeing.
            m_fmToneValueCmb = new GuardedComboBox;
            m_fmToneValueCmb->setAccessibleName("FM tone frequency");
            AetherSDR::populateCtcssToneCombo(m_fmToneValueCmb);
            AetherSDR::applyComboStyle(
                m_fmToneValueCmb, AetherSDR::ctcssToneComboStyleRules());
            m_fmToneValueCmb->setEnabled(false);
            toneRow->addWidget(m_fmToneValueCmb, 1);

            m_fmToneRxValueCmb = new GuardedComboBox;
            m_fmToneRxValueCmb->setAccessibleName("Receive CTCSS tone frequency");
            AetherSDR::populateCtcssToneCombo(m_fmToneRxValueCmb);
            AetherSDR::applyComboStyle(
                m_fmToneRxValueCmb, AetherSDR::ctcssToneComboStyleRules());
            m_fmToneRxValueCmb->setVisible(false);
            m_fmToneRxContainer = new QWidget;
            auto* toneRxRow = new QHBoxLayout(m_fmToneRxContainer);
            toneRxRow->setContentsMargins(0, 0, 0, 0);
            toneRxRow->addWidget(m_fmToneRxValueCmb, 1);
            m_fmToneRxContainer->setVisible(false);
            m_fmLayout->addWidget(m_fmToneContainer);
            m_fmLayout->addWidget(m_fmToneRxContainer);

            connect(m_fmToneModeCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [this](int idx) {
                if (m_fmToneModeCmb->signalsBlocked()) return;
                const QString mode = m_fmToneModeCmb->itemData(idx).toString();
                if (m_slice) m_slice->setFmToneMode(mode);
                configureFmToneControls();
            });
            connect(m_fmToneValueCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [this](int idx) {
                if (m_fmToneValueCmb->signalsBlocked()) return;
                if (m_slice) m_slice->setFmToneValue(m_fmToneValueCmb->itemData(idx).toString());
            });
            connect(m_fmToneRxValueCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [this](int idx) {
                if (!m_fmToneRxValueCmb->signalsBlocked() && m_slice) {
                    m_slice->setFmToneRxValue(m_fmToneRxValueCmb->itemData(idx).toString());
                }
            });

            m_fmDtcsCodeCmb = new GuardedComboBox;
            m_fmDtcsCodeCmb->setAccessibleName("DTCS code");
            m_fmDtcsCodeCmb->setPlaceholderText("DTCS code");
            AetherSDR::applyComboStyle(m_fmDtcsCodeCmb);
            m_fmDtcsCodeCmb->setVisible(false);

            m_fmDtcsPolarityCmb = new GuardedComboBox;
            m_fmDtcsPolarityCmb->setAccessibleName("DTCS polarity");
            m_fmDtcsPolarityCmb->setPlaceholderText("Polarity");
            m_fmDtcsPolarityCmb->setCurrentIndex(-1);
            AetherSDR::applyComboStyle(m_fmDtcsPolarityCmb);
            m_fmDtcsPolarityCmb->setVisible(false);

            // DTCS needs both a code and a polarity. Keep those controls on a
            // dedicated row so mixed CTCSS/DTCS modes do not compress four
            // selectors into the slice applet's narrow width.
            m_fmDtcsContainer = new QWidget;
            auto* dtcsRow = new QHBoxLayout(m_fmDtcsContainer);
            dtcsRow->setContentsMargins(0, 0, 0, 0);
            dtcsRow->setSpacing(4);
            dtcsRow->addWidget(m_fmDtcsCodeCmb, 3);
            dtcsRow->addWidget(m_fmDtcsPolarityCmb, 2);
            m_fmDtcsContainer->setVisible(false);
            m_fmLayout->addWidget(m_fmDtcsContainer);

            const auto applyDtcs = [this]() {
                if (!m_slice || m_fmDtcsCodeCmb->signalsBlocked()
                    || m_fmDtcsPolarityCmb->signalsBlocked()
                    || m_fmDtcsCodeCmb->currentIndex() < 0
                    || m_fmDtcsPolarityCmb->currentIndex() < 0) {
                    return;
                }
                const QString polarity = m_fmDtcsPolarityCmb->currentData().toString();
                m_slice->setFmDtcs(m_fmDtcsCodeCmb->currentData().toInt(),
                                   polarity.startsWith(QLatin1Char('R')),
                                   polarity.endsWith(QLatin1Char('R')));
            };
            connect(m_fmDtcsCodeCmb,
                    QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [applyDtcs](int) { applyDtcs(); });
            connect(m_fmDtcsPolarityCmb,
                    QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [applyDtcs](int) { applyDtcs(); });

            // Offset row
            auto* offRow = new QHBoxLayout;
            offRow->setSpacing(4);
            auto* offLbl = new QLabel("Offset:");
            offLbl->setStyleSheet(kLabelStyle);
            offRow->addWidget(offLbl);
            m_fmOffsetSpin = new QDoubleSpinBox;
            m_fmOffsetSpin->setAccessibleName("Repeater offset");
            m_fmOffsetSpin->setRange(0.0, 100.0);
            m_fmOffsetSpin->setDecimals(3);
            m_fmOffsetSpin->setSingleStep(0.1);
            m_fmOffsetSpin->setSuffix(" MHz");
            AetherSDR::ThemeManager::instance().applyStyleSheet(m_fmOffsetSpin, "QDoubleSpinBox { background: {{color.background.0}}; border: 1px solid {{color.background.1}}; "
                "border-radius: 3px; color: {{color.text.primary}}; font-size: 10px; padding: 1px 2px; }"
                "QDoubleSpinBox:disabled { color: {{color.text.disabled}}; }"
                "QDoubleSpinBox::up-button, QDoubleSpinBox::down-button { width: 0; }");
            offRow->addWidget(m_fmOffsetSpin, 1);
            m_fmLayout->addLayout(offRow);

            connect(m_fmOffsetSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
                    this, [this](double val) {
                if (m_fmOffsetSpin->signalsBlocked() || !m_fmOffsetSpin->isEnabled()) return;
                if (!m_slice) return;
                m_slice->setFmRepeaterOffsetFreq(val);
                m_slice->setTxOffsetFreq(SliceModel::txOffsetForDirection(
                    m_slice->repeaterOffsetDir(), val));
            });

            // Direction: − | Simplex | + | REV
            auto* dirRow = new QHBoxLayout;
            dirRow->setSpacing(2);

            auto applyDir = [this](const QString& dir) {
                if (!m_slice || !m_fmOffsetSpin->isEnabled()) return;
                m_slice->setRepeaterOffsetDir(dir);
                m_slice->setTxOffsetFreq(SliceModel::txOffsetForDirection(
                    dir, m_slice->fmRepeaterOffsetFreq()));
                m_fmOffsetDown->setChecked(dir == "down");
                m_fmSimplexBtn->setChecked(dir == "simplex");
                m_fmOffsetUp->setChecked(dir == "up");
            };

            m_fmOffsetDown = new QPushButton(QString::fromUtf8("\xe2\x88\x92"));
            m_fmOffsetDown->setAccessibleName("Repeater offset down");
            m_fmOffsetDown->setCheckable(true);
            AetherSDR::ButtonStyles::apply(m_fmOffsetDown, "vfo.offset");
            connect(m_fmOffsetDown, &QPushButton::clicked, this, [applyDir] { applyDir("down"); });
            dirRow->addWidget(m_fmOffsetDown);

            m_fmSimplexBtn = new QPushButton("Simplex");
            m_fmSimplexBtn->setAccessibleName("Repeater simplex");
            m_fmSimplexBtn->setCheckable(true);
            m_fmSimplexBtn->setChecked(true);
            AetherSDR::ButtonStyles::apply(m_fmSimplexBtn, "vfo.offset");
            connect(m_fmSimplexBtn, &QPushButton::clicked, this, [applyDir] { applyDir("simplex"); });
            dirRow->addWidget(m_fmSimplexBtn);

            m_fmOffsetUp = new QPushButton("+");
            m_fmOffsetUp->setAccessibleName("Repeater offset up");
            m_fmOffsetUp->setCheckable(true);
            AetherSDR::ButtonStyles::apply(m_fmOffsetUp, "vfo.offset");
            connect(m_fmOffsetUp, &QPushButton::clicked, this, [applyDir] { applyDir("up"); });
            dirRow->addWidget(m_fmOffsetUp);

            m_fmRevBtn = new QPushButton("REV");
            m_fmRevBtn->setObjectName("vfoFmReverseButton");
            m_fmRevBtn->setAccessibleName("Reverse repeater offset");
            m_fmRevBtn->setCheckable(true);
            AetherSDR::ButtonStyles::apply(m_fmRevBtn, "vfo.rev");
            // The same :disabled rule its three neighbours carry. Without it a
            // gated-off REV is indistinguishable from a live one, which is the
            // "dead control that looks live" failure the gate exists to remove.
            // (build 774: the rule is part of the "vfo.rev" style.)
            connect(m_fmRevBtn, &QPushButton::toggled, this, [this](bool on) {
                if (m_fmRevBtn->signalsBlocked() || !m_slice
                    || usesTransmitFrequencyCheck()) return;
                double offset = m_slice->fmRepeaterOffsetFreq();
                const QString& dir = m_slice->repeaterOffsetDir();
                if (dir == "up") m_slice->setTxOffsetFreq(on ? -offset : offset);
                else if (dir == "down") m_slice->setTxOffsetFreq(on ? offset : -offset);
            });
            connect(m_fmRevBtn, &QPushButton::pressed, this, [this] {
                if (usesTransmitFrequencyCheck()) {
                    m_xfcHeldByThisControl = true;
                    m_radioModel->setTransmitFrequencyCheck(true);
                }
            });
            connect(m_fmRevBtn, &QPushButton::released, this, [this] {
                releaseTransmitFrequencyCheck();
            });
            m_fmRevBtn->installEventFilter(this);
            dirRow->addWidget(m_fmRevBtn);

            m_fmLayout->addLayout(dirRow);

            m_fmContainer->hide();
            dspVb->addWidget(m_fmContainer);
        }

        // Leveled DSP buttons retarget the shared slider on each toggle.
        // ON pushes onto the activation stack (most recent at top); OFF
        // pops it and falls back to whichever earlier-activated DSP is
        // still on.  Slider hides when the stack is empty.
        auto wireLeveledDsp = [this](QPushButton* btn,
                                     void (SliceModel::* setter)(bool),
                                     DspLevelTarget tag) {
            connect(btn, &QPushButton::toggled, this, [this, setter, tag](bool on) {
                if (!m_updatingFromModel && m_slice) (m_slice->*setter)(on);
                if (on) pushDspLevelTarget(tag);
                else    popDspLevelTarget(tag);
            });
        };
        wireLeveledDsp(m_nrBtn,   &SliceModel::setNr,   LvlNR);
        // NB is the one leveled DSP that is NOT a plain toggle, because WDSP has
        // two impulse blankers and only one may run. Where this host runs them
        // the button cycles Off -> NB -> NB2 -> Off; everywhere else it is the
        // toggle it always was, since a radio-side blanker has no second state
        // to offer.
        //
        // Wired on toggled() like its siblings, so the shared level row keeps
        // tracking it, with the NB2 leg reached by RE-CHECKING the button inside
        // the handler that saw it go off. The alternative — a clicked() handler
        // driving check state itself — would have to fight Qt's own toggle on
        // every press.
        connect(m_nbBtn, &QPushButton::toggled, this, [this](bool on) {
            if (m_updatingFromModel || !m_slice) {
                if (on) pushDspLevelTarget(LvlNB);
                else    popDspLevelTarget(LvlNB);
                return;
            }
            if (on) {
                m_slice->setNbKind(AetherSDR::NoiseBlankerKind::Impulse);
                pushDspLevelTarget(LvlNB);
                refreshNbControls();
                return;
            }
            // Going off. On a host-blanker radio that is the middle of the
            // cycle: NB2 next, and the button goes straight back to checked
            // without the model ever seeing an Off it did not ask for.
            if (m_hasHostNoiseBlanker
                && m_slice->nbKind() == AetherSDR::NoiseBlankerKind::Impulse) {
                m_slice->setNbKind(AetherSDR::NoiseBlankerKind::Advanced);
                m_updatingFromModel = true;
                QSignalBlocker sb(m_nbBtn);
                m_nbBtn->setChecked(true);
                m_updatingFromModel = false;
                pushDspLevelTarget(LvlNB);
                refreshNbControls();
                return;
            }
            m_slice->setNbKind(AetherSDR::NoiseBlankerKind::Off);
            popDspLevelTarget(LvlNB);
            refreshNbControls();
        });
        wireLeveledDsp(m_anfBtn,  &SliceModel::setAnf,  LvlAnf);
        wireLeveledDsp(m_nrlBtn,  &SliceModel::setNrl,  LvlNrl);
        wireLeveledDsp(m_nrsBtn,  &SliceModel::setNrs,  LvlNrs);
        wireLeveledDsp(m_nrfBtn,  &SliceModel::setNrf,  LvlNrf);
        wireLeveledDsp(m_anflBtn, &SliceModel::setAnfl, LvlAnfl);
        wireLeveledDsp(m_mnBtn,   &SliceModel::setMn,   LvlMn);
        // Toggle-only DSPs — do not interact with the shared slider.
        connect(m_rnnBtn,  &QPushButton::toggled, this, [this](bool on) { if (!m_updatingFromModel && m_slice) m_slice->setRnn(on); });
        connect(m_anftBtn, &QPushButton::toggled, this, [this](bool on) { if (!m_updatingFromModel && m_slice) m_slice->setAnft(on); });
        connect(m_apfBtn,  &QPushButton::toggled, this, [this](bool on) { if (!m_updatingFromModel && m_slice) m_slice->setApf(on); });

        m_tabStack->addWidget(dspTab);
    }

    // Tab 2: Mode — dropdown + filter preset grid
    {
        auto* modeTab = new QWidget;
        auto* vb = new QVBoxLayout(modeTab);
        vb->setContentsMargins(2, 2, 2, 2);
        vb->setSpacing(3);

        // Mode dropdown (same style as RxApplet)
        m_modeCombo = new GuardedComboBox;
        m_modeCombo->setFixedHeight(26);
        // Default modes — replaced dynamically when slice connects and sends mode_list
        m_modeCombo->addItems(filterUnavailableDigitalVoiceModes(
            {"USB", "LSB", "CW", "AM", "SAM", "FM",
             "NFM", "DFM", "DSTR", "DIGU", "DIGL", "RTTY"}));
#ifdef HAVE_RADE
        m_modeCombo->addItem("FDV");
#endif
        AetherSDR::applyComboStyle(m_modeCombo);
        m_modeCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        connect(m_modeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int) {
            if (m_modeCombo->signalsBlocked()) return;
            QString mode = m_modeCombo->currentText();
#ifdef HAVE_RADE
            if (mode == "FDV") {
                emit radeActivated(true, m_slice ? m_slice->sliceId() : -1);
                return;
            }
            // Only deactivate RADE if it was active on THIS slice's widget —
            // same guard used by the quick-mode buttons below (line ~1514).
            // Without this, any slice switching away from a non-RADE mode
            // would fire radeActivated(false) and kill RADE on a different pan.
            if (m_radeActive)
                emit radeActivated(false, m_slice ? m_slice->sliceId() : -1);
#endif
            if (!m_updatingFromModel && m_slice)
                m_slice->setMode(mode);
        });

        // ANAN fork build 329 (operator, 12.11): the dropdown became an
        // ordinary button like the others, and a second row was added -- two
        // rows of four mode buttons. Right-click any button to choose its
            // mode (the radio's own mode list). A second press on the active
        // sideband mode swaps the sideband (build 336). The combo stays as a
        // hidden model mirror.
        m_modeCombo->setParent(modeTab);
        m_modeCombo->hide();
        auto& settings = AppSettings::instance();
        // Build 361 (operator, 13.11: "fix my current buttons as the
        // defaults"): the operator's own set, read from his settings --
        // SSB, AM, SAM, FDV / CWL, SAM, DIGU, FM. The sideband buttons swap on
        // a second click (LSB <-> USB, CWL <-> CW), so one of each is enough.
        // Build 447 (operator, 16.11, the same request again): row 2's second
        // button is FTX (his settings: ModeButton5 = FTX).
        static const char* kDefaults[kQuickModeButtons] = {
#ifdef HAVE_RADE
            "LSB", "AM", "SAM", "FDV",     // row 1
#else
            "LSB", "AM", "SAM", "CW",      // row 1 (no FreeDV in this build)
#endif
            "CWL", "FTX", "DIGU", "FM"};   // row 2
        for (int i = 0; i < kQuickModeButtons; ++i) {
            QString a = settings.value(quickModeKey(i), QString::fromLatin1(kDefaults[i])).toString();
            // ANAN-100D port: the RADE pseudo-mode is now "FDV" (FreeDV).
            if (a == QLatin1String("RADE"))
                a = QStringLiteral("FDV");
            // Build 336: the neutral SSB / DIG entries are gone; a saved one
            // becomes the upper-sideband mode.
            if (a == QLatin1String("SSB"))
                a = QStringLiteral("USB");
            else if (a == QLatin1String("DIG"))
                a = QStringLiteral("DIGU");
            m_quickModeAssign[i] = a;
        }

        QHBoxLayout* modeRows[2] = {new QHBoxLayout, new QHBoxLayout};
        for (auto* r : modeRows)
            r->setSpacing(2);
        for (int i = 0; i < kQuickModeButtons; ++i) {
            auto* btn = new QPushButton(m_quickModeAssign[i]);
            // Build 843: found by the bottom bar's mode buttons (their mirror).
            btn->setObjectName(QStringLiteral("vfoQuickMode%1").arg(i));
            btn->setCheckable(true);
            btn->setFixedHeight(26);
            AetherSDR::ButtonStyles::apply(btn, "vfo.mode");
            btn->setToolTip(sidebandPartner(m_quickModeAssign[i]).isEmpty()
                ? tr("Click: this mode. Right-click: choose the button's mode.")
                : tr("Click: this mode; click again: the other sideband. "
                     "Right-click: choose the button's mode."));
            m_quickModeBtns[i] = btn;

            connect(btn, &QPushButton::clicked, this, [this, i](bool checked) {
                const QString& assign = m_quickModeAssign[i];
                if (!checked) {
                    // Don't let the user uncheck the active mode — re-check.
                    QSignalBlocker b(m_quickModeBtns[i]);
                    m_quickModeBtns[i]->setChecked(true);
                    // Build 336 (operator, 12.11: "remove the neutral values
                    // and do the toggle on the ordinary buttons with the
                    // sideband given"): a press on the ACTIVE button arrives
                    // as an uncheck. On a sideband mode (USB/LSB, DIGU/DIGL,
                    // CW/CWL) it swaps to the other sideband; any other mode
                    // stays as it is.
                    if (!m_slice)
                        return;
                    // Build 340: the lit button in FreeDV is FDV itself --
                    // nothing to swap.
                    if (fdvShown())
                        return;
                    const QString other = sidebandPartner(m_slice->mode());
                    const QStringList offered = m_slice->modeList();
                    if (other.isEmpty() || (!offered.isEmpty() && !offered.contains(other)))
                        return;
                    m_slice->setMode(other);
                    updateQuickModeButtons();
                    return;
                }
                if (!m_slice) return;
                // Build 380: FTX is not a mode of the receiver -- it takes the
                // receiver over (MainWindow::activateFtx); this flag is hidden
                // then, so the button does not stay lit.
                if (assign == QLatin1String("FTX")) {
                    updateQuickModeButtons();
                    emit ftxActivated(m_slice->sliceId());
                    return;
                }
#ifdef HAVE_RADE
                if (assign == "FDV") {
                    emit radeActivated(true, m_slice->sliceId());
                    return;
                }
                // Deactivate RADE if switching away from it
                if (m_radeActive)
                    emit radeActivated(false, m_slice->sliceId());
#endif
                m_slice->setMode(assign);
                // The highlight follows the model (its mode echo), never the
                // press alone: two buttons are not left lit at once.
                updateQuickModeButtons();
            });

            // Right-click: choose this button's mode.
            btn->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(btn, &QPushButton::customContextMenuRequested, this, [this, i, btn](const QPoint& pos) {
                QMenu menu;
                for (const QString& m : quickModeChoices()) {
                    QAction* act = menu.addAction(m, [this, i, m] {
                        // Build 353: "SSB" assigns the sideband of the band
                        // the receiver is on (LSB below 10 MHz, USB above and
                        // on 60 m); the button then IS that LSB or USB, and a
                        // second click on it swaps the sideband (build 336).
                        QString assign = m;
                        if (m == QLatin1String("SSB"))
                            assign = m_slice ? ssbSidebandFor(m_slice->frequency())
                                             : QStringLiteral("USB");
                        // Build 450: "DIGI" assigns DIGU (the digital modes'
                        // usual sideband on every band); a second click on
                        // the button swaps to DIGL, as SSB does.
                        else if (m == QLatin1String("DIGI"))
                            assign = QStringLiteral("DIGU");
                        m_quickModeAssign[i] = assign;
                        AppSettings::instance().setValue(quickModeKey(i), assign);
                        AppSettings::instance().save();
                        updateQuickModeButtons();
                    });
                    act->setCheckable(true);
                    const QString& cur = m_quickModeAssign[i];
                    act->setChecked(m == QLatin1String("SSB")
                                        ? (cur == QLatin1String("USB") || cur == QLatin1String("LSB"))
                                    : m == QLatin1String("DIGI")
                                        ? (cur == QLatin1String("DIGU") || cur == QLatin1String("DIGL"))
                                        : m == cur);
                }
                menu.exec(btn->mapToGlobal(pos));
            });

            modeRows[i / 4]->addWidget(btn, 1);
        }
        vb->addLayout(modeRows[0]);
        vb->addLayout(modeRows[1]);

        // WFM software-demod toggle lives in the spectrum overlay DAX menu
        // (mode-independent, beside the IQ-channel selector it consumes); it is
        // no longer on the flag. (#3853)

        // Filter preset grid (4 columns, rebuilt on mode change)
        auto* filterContainer = new QWidget;
        m_filterGrid = new QGridLayout(filterContainer);
        m_filterGrid->setContentsMargins(0, 0, 0, 0);
        m_filterGrid->setSpacing(2);
        for (int c = 0; c < 4; ++c)
            m_filterGrid->setColumnStretch(c, 1);
        vb->addWidget(filterContainer);

        m_tabStack->addWidget(modeTab);
    }

    // Tab 3: X/RIT — toggle, zero, ◀, Hz label, ▶ (matching RxApplet)
    {
        static constexpr int RIT_STEP_HZ = 10;

        // kAmberActive: in the button-style catalogue (ButtonStyles.cpp), part of "vfo.rit" -- build 774.
        // kRitBtnStyle: in the button-style catalogue (ButtonStyles.cpp), "vfo.rit" -- build 774.
        // kZeroBtnStyle: in the button-style catalogue (ButtonStyles.cpp), "vfo.zero" -- build 774.
        static const QString kHzLabelStyle =
            "QLabel { font-size: 10px; background: #0a0a18; border: 1px solid #1e2e3e; "
            "border-radius: 3px; padding: 0px 2px; color: #c8d8e8; }";

        auto* ritTab = new QWidget;
        auto* vb = new QVBoxLayout(ritTab);
        vb->setContentsMargins(2, 2, 2, 2);
        vb->setSpacing(2);

        // RIT row: toggle | 0 | ◀ | +0 Hz | ▶
        {
            auto* row = new QHBoxLayout;
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(0);

            m_ritBtn = new QPushButton("RIT");
            m_ritBtn->setCheckable(true);
            m_ritBtn->setFixedHeight(22);
            AetherSDR::ButtonStyles::apply(m_ritBtn, "vfo.rit");
            m_ritBtn->setToolTip("Receive Incremental Tuning \u2014 offsets the receive frequency without moving transmit.");
            row->addWidget(m_ritBtn);

            auto* zero = new QPushButton("0");
            zero->setFixedHeight(22);
            AetherSDR::ButtonStyles::apply(zero, "vfo.zero");
            connect(zero, &QPushButton::clicked, this, [this] {
                if (m_slice) m_slice->setRit(m_ritBtn->isChecked(), 0);
            });
            row->addSpacing(2);
            row->addWidget(zero);
            row->addSpacing(2);

            auto* minus = new TriBtn(TriBtn::Left);
            row->addWidget(minus);

            m_ritLabel = new ScrollableLabel("+0 Hz");
            m_ritLabel->setAlignment(Qt::AlignCenter);
            m_ritLabel->setStyleSheet(kHzLabelStyle);
            row->addWidget(m_ritLabel, 1);

            auto* plus = new TriBtn(TriBtn::Right);
            row->addWidget(plus);

            m_ritControls = {m_ritBtn, zero, minus, m_ritLabel, plus};
            m_ritBtn->setAccessibleName(tr("Receive incremental tuning"));
            zero->setAccessibleName(tr("Reset receive offset"));
            minus->setAccessibleName(tr("Decrease receive offset"));
            plus->setAccessibleName(tr("Increase receive offset"));
            m_ritLabel->setAccessibleName(tr("Receive offset"));

            connect(m_ritBtn, &QPushButton::toggled, this, [this](bool on) {
                if (!m_updatingFromModel && m_slice) m_slice->setRit(on, m_slice->ritFreq());
            });
            connect(minus, &QPushButton::clicked, this, [this] {
                if (m_slice) m_slice->setRit(m_ritBtn->isChecked(), m_slice->ritFreq() - RIT_STEP_HZ);
            });
            connect(plus, &QPushButton::clicked, this, [this] {
                if (m_slice) m_slice->setRit(m_ritBtn->isChecked(), m_slice->ritFreq() + RIT_STEP_HZ);
            });
            connect(m_ritLabel, &ScrollableLabel::scrolled, this, [this](int dir) {
                if (m_slice) m_slice->setRit(m_ritBtn->isChecked(),
                    m_slice->ritFreq() + dir * RIT_STEP_HZ);
            });
            // ANAN fork build 806 (operator, 26.11): the offset can be typed --
            // double-click (or Enter on the focused value), a number in Hz,
            // -9999..9999 (the radio's limit). The ON / OFF state stays as it is.
            m_ritLabel->setEditable(-9999, 9999);
            m_ritLabel->setToolTip(QStringLiteral("Wheel or arrows: 10 Hz steps. Double-click to type the offset in Hz."));
            m_ritLabel->setEditorStyler([](QWidget* editor) {
                AetherSDR::ThemeManager::instance().applyStyleSheet(editor,
                    "QLineEdit { font-size: 11px; color: {{color.text.primary}}; background: {{color.background.0}}; "
                    "border: 1px solid {{color.background.1}}; border-radius: 3px; padding: 1px 3px; }");
            });
            connect(m_ritLabel, &ScrollableLabel::editCommitted, this, [this](int hz) {
                if (m_slice) m_slice->setRit(m_ritBtn->isChecked(), hz);
            });

            vb->addLayout(row);
        }

        // XIT row: toggle | 0 | ◀ | +0 Hz | ▶
        {
            auto* row = new QHBoxLayout;
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(0);

            m_xitBtn = new QPushButton("XIT");
            m_xitBtn->setCheckable(true);
            m_xitBtn->setFixedHeight(22);
            AetherSDR::ButtonStyles::apply(m_xitBtn, "vfo.rit");
            m_xitBtn->setToolTip("Transmit Incremental Tuning \u2014 offsets the transmit frequency without moving receive.");
            row->addWidget(m_xitBtn);

            auto* zero = new QPushButton("0");
            zero->setFixedHeight(22);
            AetherSDR::ButtonStyles::apply(zero, "vfo.zero");
            connect(zero, &QPushButton::clicked, this, [this] {
                if (m_slice) m_slice->setXit(m_xitBtn->isChecked(), 0);
            });
            row->addSpacing(2);
            row->addWidget(zero);
            row->addSpacing(2);

            auto* minus = new TriBtn(TriBtn::Left);
            row->addWidget(minus);

            m_xitLabel = new ScrollableLabel("+0 Hz");
            m_xitLabel->setAlignment(Qt::AlignCenter);
            m_xitLabel->setStyleSheet(kHzLabelStyle);
            row->addWidget(m_xitLabel, 1);

            auto* plus = new TriBtn(TriBtn::Right);
            row->addWidget(plus);

            connect(m_xitBtn, &QPushButton::toggled, this, [this](bool on) {
                if (!m_updatingFromModel && m_slice) m_slice->setXit(on, m_slice->xitFreq());
            });
            connect(minus, &QPushButton::clicked, this, [this] {
                if (m_slice) m_slice->setXit(m_xitBtn->isChecked(), m_slice->xitFreq() - RIT_STEP_HZ);
            });
            connect(plus, &QPushButton::clicked, this, [this] {
                if (m_slice) m_slice->setXit(m_xitBtn->isChecked(), m_slice->xitFreq() + RIT_STEP_HZ);
            });
            connect(m_xitLabel, &ScrollableLabel::scrolled, this, [this](int dir) {
                if (m_slice) m_slice->setXit(m_xitBtn->isChecked(),
                    m_slice->xitFreq() + dir * RIT_STEP_HZ);
            });
            // ANAN fork build 806 (operator, 26.11): the offset can be typed --
            // double-click (or Enter on the focused value), a number in Hz,
            // -9999..9999 (the radio's limit). The ON / OFF state stays as it is.
            m_xitLabel->setEditable(-9999, 9999);
            m_xitLabel->setToolTip(QStringLiteral("Wheel or arrows: 10 Hz steps. Double-click to type the offset in Hz."));
            m_xitLabel->setEditorStyler([](QWidget* editor) {
                AetherSDR::ThemeManager::instance().applyStyleSheet(editor,
                    "QLineEdit { font-size: 11px; color: {{color.text.primary}}; background: {{color.background.0}}; "
                    "border: 1px solid {{color.background.1}}; border-radius: 3px; padding: 1px 3px; }");
            });
            connect(m_xitLabel, &ScrollableLabel::editCommitted, this, [this](int hz) {
                if (m_slice) m_slice->setXit(m_xitBtn->isChecked(), hz);
            });

            vb->addLayout(row);
        }

        m_tabStack->addWidget(ritTab);
    }

    // Tab 4: DAX
    {
        auto* daxTab = new QWidget;
        auto* vb = new QVBoxLayout(daxTab);
        vb->setContentsMargins(2, 2, 2, 2);
        vb->setSpacing(2);

        auto* row = new QHBoxLayout;
        row->setSpacing(3);
        auto* lbl = new QLabel("DAX Ch");
        lbl->setStyleSheet(kLabelStyle);
        row->addWidget(lbl);
        m_daxCmb = new GuardedComboBox;
        populateDaxCombo();  // capacity-gated; rebuilt on connect (setRadioModel)
        AetherSDR::applyComboStyle(m_daxCmb);
        row->addWidget(m_daxCmb, 1);
        vb->addLayout(row);

        connect(m_daxCmb, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int idx) {
            if (!m_updatingFromModel && m_slice)
                m_slice->setDaxChannel(idx);  // 0=Off, 1..N=channels (N=radio capacity)
        });

        m_tabStack->addWidget(daxTab);
    }
}

// ── Tab switching ─────────────────────────────────────────────────────────────

// Close whichever tab panel (DSP/Mode/X-RIT/DAX) is currently open, resetting
// its button to the inactive style.  No-op if none is open.  Used to keep the
// meter selector and the tab panels mutually exclusive.
void VfoWidget::closeActiveTab()
{
    if (m_activeTab < 0) {
        return;
    }
    if (m_tabStack) {
        m_tabStack->hide();
    }
    const int closedTab = m_activeTab;
    m_activeTab = -1;
    deactivateTabButton(closedTab);
}

// Open or close the S-Meter / SmartMTR selector.  Single source of truth for
// the selector state: toggles the menu row + its underline-room spacer, keeps
// mutual-exclusion with the tab panels, refits the flag, and recomposites over
// the GPU spectrum.
void VfoWidget::setMeterMenuOpen(bool open)
{
    if (!m_meterMenuRow) {
        return;
    }
    m_meterMenuOpen = open;
    m_meterMenuRow->setVisible(open);
    // The underline-room spacer tracks the menu: shown only while open so the
    // closed view stays pixel-exact. (#SmartMTR)
    if (m_meterUnderlineRoom) {
        m_meterUnderlineRoom->setVisible(open);
    }
    if (open) {
        closeActiveTab();  // mutual exclusion with the DSP/Mode/... tabs
    }
    // Refit via relayoutToCurrentContent(), not adjustSize(): the post-#3706
    // layout pins the flag with setFixedHeight(), so a bare adjustSize() can't
    // grow it to make room for the menu row. relayoutToCurrentContent() first
    // clears the min/max clamp, then recomputes and re-pins. (#SmartMTR)
    relayoutToCurrentContent();
    update();      // repaint the meter-strip underline
    // The flag composites over the GPU spectrum (QRhiWidget); our update()
    // doesn't refresh the parent's texture, so force a recomposite. (#SmartMTR)
    if (QWidget* p = parentWidget()) {
        p->update();
    }
}

void VfoWidget::showTab(int index)
{
    if (m_activeTab == index) {
        // Toggle off — collapse content
        const int closedTab = m_activeTab;
        m_tabStack->hide();
        m_activeTab = -1;
        deactivateTabButton(closedTab);
    } else {
        if (m_activeTab >= 0) {
            const int closedTab = m_activeTab;
            m_activeTab = -1;
            deactivateTabButton(closedTab);
        }
        m_activeTab = index;
        AetherSDR::ButtonStyles::apply(m_tabBtns[index], "vfo.tab.active");
        m_tabBtns[index]->setChecked(true);
        m_tabStack->setCurrentIndex(index);
        m_tabStack->show();
        // Mutual exclusion: opening a tab closes the meter selector.
        if (m_meterMenuOpen) {   // #3773 — single source of truth (the row may be hidden mid-sprite)
            setMeterMenuOpen(false);
        }
    }
    relayoutToCurrentContent();
}

void VfoWidget::setDaxVisible(bool visible)
{
    if (m_daxTabIndex < 0 || m_tabBtns.size() <= m_daxTabIndex)
        return;
    if (!visible && m_activeTab == m_daxTabIndex)
        closeActiveTab();
    m_tabBtns[m_daxTabIndex]->setVisible(visible);
    // Separator i sits immediately before tab i+1; hide the DAX separator too
    // so an Icom VFO does not retain an orphan trailing bar.
    if (m_daxTabIndex > 0 && m_tabSeparators.size() >= m_daxTabIndex)
        m_tabSeparators[m_daxTabIndex - 1]->setVisible(visible);
}

void VfoWidget::updateDspTabAccent()
{
    if (m_tabBtns.size() <= 1) {
        return;
    }

    const auto activeWhenAvailable = [](const QPushButton* button, bool active) {
        return active && button && !button->isHidden();
    };
    const bool radioDspActive = m_slice
        && (activeWhenAvailable(m_nbBtn, m_slice->nbOn())
            || activeWhenAvailable(m_nrBtn, m_slice->nrOn())
            || activeWhenAvailable(m_anfBtn, m_slice->anfOn())
            || activeWhenAvailable(m_nrlBtn, m_slice->nrlOn())
            || activeWhenAvailable(m_nrsBtn, m_slice->nrsOn())
            || activeWhenAvailable(m_rnnBtn, m_slice->rnnOn())
            || activeWhenAvailable(m_nrfBtn, m_slice->nrfOn())
            || activeWhenAvailable(m_anflBtn, m_slice->anflOn())
            || activeWhenAvailable(m_anftBtn, m_slice->anftOn())
            || activeWhenAvailable(m_mnBtn, m_slice->mnOn())
            || activeWhenAvailable(m_apfBtn, m_slice->apfOn()));
    const bool dspActive = radioDspActive || m_aetherDspActive;
    QPushButton* dspTabButton = m_tabBtns[1];

    const QString accessibleName = dspActive
        ? tr("DSP settings (DSP active)")
        : tr("DSP settings");
    if (dspTabButton->accessibleName() != accessibleName) {
        dspTabButton->setAccessibleName(accessibleName);
        QAccessibleEvent event(dspTabButton, QAccessible::NameChanged);
        QAccessible::updateAccessibility(&event);
    }

    // Cyan remains the unambiguous open-panel state. Green is the persistent
    // closed-panel cue that at least one radio or client DSP is engaged.
    if (m_activeTab != 1) {
        // Guard the repaint like the accessible name above: a single radio
        // status packet re-runs this up to 9x (SliceModel::applyChanges emits
        // the DSP signals unconditionally), and setStyleSheet() forces a full
        // style recompute even when the accent is unchanged.
        // (build 773: ThemeManager::applyStyleSheet skips setStyleSheet when
        // the resolved sheet is unchanged -- the same guard.)
        AetherSDR::ButtonStyles::apply(dspTabButton, dspActive ? "vfo.tab.dsp" : "vfo.tab");
    }

    // ANAN fork build 786: the X/RIT tab (index 3), closed, is lit amber --
    // the RIT / XIT buttons' colour. Run with the DSP accent: every place
    // that refreshes that one refreshes this one too.
    constexpr int kRitTab = 3;
    if (m_tabBtns.size() > kRitTab && m_activeTab != kRitTab) {
        // Build 804 (operator, 26.11): lit only while RIT or XIT is switched
        // ON by its button (an offset kept while off no longer lights it).
        const bool ritSet = m_slice && (m_slice->ritOn() || m_slice->xitOn());
        AetherSDR::ButtonStyles::apply(m_tabBtns[kRitTab], ritSet ? "vfo.tab.rit" : "vfo.tab");
    }
}

// Drop a just-closed tab button back to its resting style. The caller must
// already have cleared m_activeTab so the DSP tab (index 1) resolves its
// persistent closed-panel accent here; every other tab returns to the plain
// label style.
void VfoWidget::deactivateTabButton(int closedTab)
{
    if (closedTab < 0 || closedTab >= m_tabBtns.size()) {
        return;
    }
    m_tabBtns[closedTab]->setChecked(false);
    if (closedTab == 1 || closedTab == 3) {   // build 786: X/RIT has its accent too
        updateDspTabAccent();
    } else {
        AetherSDR::ButtonStyles::apply(m_tabBtns[closedTab], "vfo.tab");
    }
}

void VfoWidget::setCollapsed(bool collapsed, bool persist)
{
    if (m_collapsed == collapsed) return;
    // Build 864: a flag in its applet window does not collapse.
    if (collapsed && m_appletMode) return;
    m_collapsed = collapsed;
    QTimer::singleShot(0, this, [this] { syncFdvTextGeometry(); });   // build 338

    // Persist per-slice preference (not for minimal mode, build 464)
    if (m_slice && persist) {
        auto& s = AppSettings::instance();
        s.setValue(QString("SliceFlagCollapsed_%1").arg(m_slice->sliceId()),
                   collapsed ? "True" : "False");
    }

    if (collapsed) {
        // Remember which children were already hidden so we don't show them on expand
        m_hiddenBeforeCollapse.clear();
        const QList<QWidget*> children = findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly);
        for (QWidget* child : children) {
            // ANAN fork build 897: isHidden(), not !isVisible() -- while the
            // flag itself is hidden (detached to its applet, build 864) every
            // child reads "not visible", all were remembered as hidden and an
            // expand brought back none of them: an empty flag.
            if (child->isHidden()) {
                m_hiddenBeforeCollapse.insert(child);
            }
            child->setVisible(false);
            // Make children ignore mouse events so external code that shows
            // them (e.g. updateSplitBadge) can't intercept our clicks
            child->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        }
        // Hide external buttons (and remember their state)
        if (m_closeSliceBtn) {
            if (!m_suppressed && m_closeSliceBtn->isHidden()) m_hiddenBeforeCollapse.insert(m_closeSliceBtn);
            m_closeSliceBtn->hide();
        }
        if (m_lockVfoBtn) {
            if (!m_suppressed && m_lockVfoBtn->isHidden()) m_hiddenBeforeCollapse.insert(m_lockVfoBtn);
            m_lockVfoBtn->hide();
        }
        if (m_recordBtn) {
            if (!m_suppressed && m_recordBtn->isHidden()) m_hiddenBeforeCollapse.insert(m_recordBtn);
            m_recordBtn->hide();
        }
        if (m_playBtn) {
            if (!m_suppressed && m_playBtn->isHidden()) m_hiddenBeforeCollapse.insert(m_playBtn);
            m_playBtn->hide();
        }

        // Resize to narrow collapsed width with fixed height for painted content
        setMinimumWidth(COLLAPSED_W);
        setMaximumWidth(COLLAPSED_W);
        setFixedHeight(44);  // slice badge (20) + gap (2) + TX badge (16) + padding (6)

        // Show collapsed frequency label and position it immediately
        if (m_collapsedFreqLabel) {
            updateFreqLabel();
            updateCollapsedFrequencyLabel();
            if (!m_suppressed)   // build 864
                m_collapsedFreqLabel->show();
        }
        updateSmartMtrValueText();   // build 547: shows and places the numbers
    } else {
        // Restore full width, remove fixed height constraint
        setMinimumWidth(WIDGET_W);
        setMaximumWidth(WIDGET_W);
        setMinimumHeight(0);
        setMaximumHeight(QWIDGETSIZE_MAX);

        // Hide collapsed frequency label
        if (m_collapsedFreqLabel) {
            m_collapsedFreqLabel->hide();
        }
        updateSmartMtrValueText();   // build 547: back to the flag's own label

        // Restore only widgets that were visible before collapse.
        // Block signals on interactive buttons during restore to prevent
        // spurious clicked/toggled signals from visibility changes.
        const QList<QWidget*> children = findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly);
        for (QWidget* child : children) {
            child->setAttribute(Qt::WA_TransparentForMouseEvents, false);
            if (!m_hiddenBeforeCollapse.contains(child)) {
                QSignalBlocker sb(child);
                child->setVisible(true);
            }
        }
        // Tab stack starts hidden (opened by tab clicks)
        if (m_tabStack) {
            m_tabStack->hide();
            m_activeTab = -1;
            for (QPushButton* btn : m_tabBtns) {
                AetherSDR::ButtonStyles::apply(btn, "vfo.tab");
                btn->setChecked(false);
            }
            updateDspTabAccent();
        }
        // Restore external buttons to pre-collapse state and reposition them
        // based on the new expanded width (they were positioned for COLLAPSED_W)
        {
            const int btnSize = 20;
            const int gap = 2;
            int btnX;
            if (m_lastOnLeft)
                btnX = pos().x() - btnSize - gap;
            else
                btnX = pos().x() + WIDGET_W + gap;

            int btnY = pos().y();
            // Build 864: a suppressed flag's buttons stay hidden.
            if (m_suppressed)
                m_hiddenBeforeCollapse.unite(QSet<QWidget*>{m_closeSliceBtn.data(), m_lockVfoBtn.data(),
                                                            m_recordBtn.data(), m_playBtn.data()});
            if (m_closeSliceBtn && !m_hiddenBeforeCollapse.contains(m_closeSliceBtn)) {
                m_closeSliceBtn->show();
                m_closeSliceBtn->move(btnX, btnY);
                btnY += btnSize + gap;
            }
            if (m_lockVfoBtn && !m_hiddenBeforeCollapse.contains(m_lockVfoBtn)) {
                m_lockVfoBtn->show();
                m_lockVfoBtn->move(btnX, btnY);
                btnY += btnSize + gap;
            }
            if (m_recordBtn && !m_hiddenBeforeCollapse.contains(m_recordBtn)) {
                m_recordBtn->show();
                m_recordBtn->move(btnX, btnY);
                btnY += btnSize + gap;
            }
            if (m_playBtn && !m_hiddenBeforeCollapse.contains(m_playBtn)) {
                m_playBtn->show();
                m_playBtn->move(btnX, btnY);
            }
        }
        m_hiddenBeforeCollapse.clear();

        // Let syncFromSlice restore mode-dependent widget visibility
        syncFromSlice();
    }

    // Re-evaluate the extremes labels strip: hidden while collapsed, restored on
    // expand (it's a parent-child, not auto-managed by the loops above).
    pushSmartMtrOptions();

    relayoutToCurrentContent();
    update();
    emit collapsedStateChanged(m_collapsed);   // build 493

    // Trigger parent repaint so SpectrumWidget repositions us and the freq label
    if (parentWidget()) {
        parentWidget()->update();
    }
}

// ── Positioning ───────────────────────────────────────────────────────────────

void VfoWidget::setDiversityAllowed(bool allowed)
{
    m_diversityAllowed = allowed;
    if (m_divBtn) m_divBtn->setVisible(allowed);
    syncEscPanelVisibility();
}

void VfoWidget::setEscControlsAvailable(bool available)
{
    if (m_escControlsAvailable == available) {
        return;
    }
    m_escControlsAvailable = available;
    syncEscPanelVisibility();
}

void VfoWidget::syncEscPanelVisibility()
{
    if (!m_escPanel) {
        return;
    }

    const bool showEscPanel =
        m_diversityAllowed
        && m_escControlsAvailable
        && m_slice
        && m_slice->diversity()
        && !m_slice->isDiversityChild();

    if (showEscPanel) {
        m_escPanel->setMinimumHeight(0);
        m_escPanel->setMaximumHeight(QWIDGETSIZE_MAX);
        m_escPanel->setEnabled(true);
    } else {
        // This page is an overlay, not a normal window-managed layout. Force
        // hidden ESC controls to contribute zero height so the VFO flag shrinks
        // immediately when Kiwi receive makes ESC unavailable.
        m_escPanel->setEnabled(false);
        m_escPanel->setMinimumHeight(0);
        m_escPanel->setMaximumHeight(0);
    }
    m_escPanel->setVisible(showEscPanel);
    relayoutToCurrentContent();
}

void VfoWidget::syncTabStackHeightToCurrentPage()
{
    if (!m_tabStack) {
        return;
    }
    if (!m_tabStack->isVisible()) {
        m_tabStack->setMinimumHeight(0);
        m_tabStack->setMaximumHeight(QWIDGETSIZE_MAX);
        for (int i = 0; i < m_tabStack->count(); ++i) {
            if (QWidget* tab = m_tabStack->widget(i)) {
                tab->setMinimumHeight(0);
                tab->setMaximumHeight(QWIDGETSIZE_MAX);
            }
        }
        return;
    }

    QWidget* page = m_tabStack->currentWidget();
    if (!page) {
        return;
    }
    for (int i = 0; i < m_tabStack->count(); ++i) {
        if (QWidget* tab = m_tabStack->widget(i)) {
            tab->setMinimumHeight(0);
            tab->setMaximumHeight(QWIDGETSIZE_MAX);
        }
    }
    if (page->layout()) {
        page->layout()->invalidate();
        page->layout()->activate();
    }

    const int pageHeight = page->layout()
        ? qMax(page->layout()->minimumSize().height(), page->layout()->sizeHint().height())
        : page->sizeHint().height();
    if (pageHeight > 0) {
        page->setMinimumHeight(pageHeight);
        page->setMaximumHeight(pageHeight);
        page->resize(page->width(), pageHeight);
        m_tabStack->setMinimumHeight(pageHeight);
        m_tabStack->setMaximumHeight(pageHeight);
        m_tabStack->resize(m_tabStack->width(), pageHeight);
    }
}

void VfoWidget::relayoutToCurrentContent()
{
    syncTabStackHeightToCurrentPage();
    if (layout()) {
        layout()->invalidate();
        layout()->activate();
    }
    if (!m_collapsed) {
        setMinimumHeight(0);
        setMaximumHeight(QWIDGETSIZE_MAX);
        const int desiredHeight = sizeHint().height();
        if (desiredHeight > 0) {
            setFixedHeight(desiredHeight);
            setGeometry(x(), y(), width(), desiredHeight);
        } else {
            adjustSize();
        }
    }
    updateGeometry();
    update();
    if (parentWidget()) {
        parentWidget()->update();
    }
}

void VfoWidget::setSmartSdrPlus(bool has)
{
    if (m_hasSmartSdrPlus == has) return;
    m_hasSmartSdrPlus = has;
    if (m_slice) rebuildFilterButtons();
}

// Single source of truth for the extended firmware DSP filters' visibility
// (NRS/RNN/NRF, 8000-series). Hidden on FM-family RF modes
// (FM/NFM/DFM/DSTR); RNN is
// additionally hidden on CW/CWL. Called from setSlice(), syncFromSlice(), and
// setHasExtendedDsp() so those three paths can no longer drift (they had
// disagreed on DFM). Caller must hold a valid m_slice and drive its own
// relayoutDspGrid(). (#2177)
void VfoWidget::updateExtendedDspVisibility()
{
    const QString mode = m_slice->mode();
    const bool isFm = isFmRfMode(mode);
    const bool isCw = isCwMode(mode);
    m_nrsBtn->setVisible(!isFm && m_hasExtendedDsp);
    m_rnnBtn->setVisible(!isCw && !isFm && m_hasExtendedDsp);
    m_nrfBtn->setVisible(!isFm && m_hasExtendedDsp);
}

// The one owner of the radio-side DSP buttons' visibility. Each button is its
// cached mode eligibility ANDed with the capability, so the two mode recompute
// sites and setHasRadioSideDsp() cannot disagree about who won.
//
// Note the asymmetry with updateExtendedDspVisibility() above: that one derives
// mode itself, which is safe because its three callers agreed on the rule once
// #2177 unified them. These six do NOT have an agreed rule — see the comment on
// m_*ModeOk in the header — so mode stays where it is computed and only the
// capability is applied here.
void VfoWidget::applyRadioSideDspVisibility()
{
    const auto controls = m_radioModel && m_radioModel->isConnected()
        ? m_radioModel->backendCapabilities().receiveDspControl : std::nullopt;
    using Feature = ReceiveDspControl::Feature;
    const auto supplied = [&controls](Feature feature, bool legacy) {
        return controls ? controls->features.contains(feature) : legacy;
    };
    m_nrBtn->setVisible(m_nrModeOk && (controls || supplied(Feature::Nr, m_hasRadioSideDsp)));
    // NB is the one member of the trio that does NOT need the radio to run its
    // own DSP: on a direct-sampling backend this host blanks the IQ itself, so
    // the button drives something real. OR'd rather than replaced, because on a
    // Flex the blanker is still the radio's — see
    // RadioCapabilities::hasHostNoiseBlanker.
    m_nbBtn->setVisible(m_nbModeOk && (controls || supplied(Feature::Nb, m_hasRadioSideDsp || m_hasHostNoiseBlanker)));
    // ANAN port: like NB, ANF may run on this host (hasHostAutoNotch). Read
    // straight from the capabilities: every path that changes them (connect,
    // disconnect) already lands here through setHasHostNoiseBlanker().
    const bool hostAutoNotch = m_radioModel && m_radioModel->isConnected()
        && m_radioModel->backendCapabilities().hasHostAutoNotch;
    m_anfBtn->setVisible(m_anfModeOk && (controls || supplied(Feature::Anf, m_hasRadioSideDsp || hostAutoNotch)));
    // The LMS/FFT three carry a SECOND capability on top of the first. A radio
    // can run its own DSP without running FlexRadio's — see
    // RadioCapabilities::hasLmsNoiseFilters.
    m_nrlBtn->setVisible(m_nrlModeOk && m_hasRadioSideDsp && m_hasLmsNoiseFilters);
    m_anflBtn->setVisible(m_anflModeOk && m_hasRadioSideDsp && m_hasLmsNoiseFilters);
    m_anftBtn->setVisible(m_anftModeOk && m_hasRadioSideDsp && m_hasLmsNoiseFilters);
    m_mnBtn->setVisible(m_mnModeOk && (controls || supplied(Feature::ManualNotch, m_hasRadioSideDsp && m_hasManualNotch)));
    if (m_filterAvailability) { m_filterAvailability->refreshEngaged(); }
}

void VfoWidget::setHasLmsNoiseFilters(bool has)
{
    if (m_hasLmsNoiseFilters == has)
        return;
    m_hasLmsNoiseFilters = has;
    // Same late-arrival hazard as setHasRadioSideDsp below.
    if (!m_slice)
        return;
    applyRadioSideDspVisibility();
    relayoutDspGrid();
}

bool VfoWidget::acceptsFilterEdges(int low, int high) const
{
    if (!m_slice) {
        return false;
    }
    return ModeFilters::acceptsFilterEdges(m_slice->mode(),
        m_receiveFilterControl ? &*m_receiveFilterControl : nullptr,
        !m_radioFilterWidths.isEmpty(), {low, high});
}

QVector<int> VfoWidget::defaultFilterWidths(const QString& mode) const
{
    return ModeFilters::widthsForMode(mode,
        m_receiveFilterControl ? &*m_receiveFilterControl : nullptr);
}

void VfoWidget::setRadioFilterWidths(const QList<int>& widthsHz)
{
    const QVector<int> wanted(widthsHz.begin(), widthsHz.end());
    if (wanted == m_radioFilterWidths)
        return;   // rides capabilitiesChanged, which repeats on every edge
    m_radioFilterWidths = wanted;
    if (!m_slice)
        return;   // updateModeTab() reads the field when the slice arrives
    updateModeTab();
}

void VfoWidget::setRadioFilterControl(const RxFilterControl& control)
{
    if (control == m_radioFilterControl) {
        return;
    }
    m_radioFilterControl = control;
    if (!control.presets.isEmpty()) {
        QVector<int> widths;
        widths.reserve(control.presets.size());
        for (const RxFilterPreset& preset : control.presets) {
            widths.append(preset.widthHz);
        }
        m_radioFilterWidths = widths;
    }
    if (m_slice) {
        updateModeTab();
    }
}

void VfoWidget::setHasManualNotch(bool has)
{
    if (m_hasManualNotch == has)
        return;
    m_hasManualNotch = has;
    if (!m_slice)
        return;
    applyRadioSideDspVisibility();
    relayoutDspGrid();
}

void VfoWidget::setHasRadioSideDsp(bool has)
{
    if (m_hasRadioSideDsp == has)
        return;
    m_hasRadioSideDsp = has;
    // Same late-arrival hazard setHasExtendedDsp() documents below: the backend's
    // capability can land AFTER the slice's initial DSP layout, and without a
    // refresh here the flag would flip while the buttons kept their old state
    // until the next mode change. Before a slice exists the two mode recompute
    // sites read the flag on their own.
    if (!m_slice)
        return;
    applyRadioSideDspVisibility();
    relayoutDspGrid();
}

void VfoWidget::setHasHostNoiseBlanker(bool has)
{
    if (m_hasHostNoiseBlanker == has)
        return;
    m_hasHostNoiseBlanker = has;
    // Same late-arrival hazard as setHasRadioSideDsp above.
    if (!m_slice)
        return;
    applyRadioSideDspVisibility();
    relayoutDspGrid();
    // A radio that does not run the blanker here cannot reach NB2, so the fill
    // row goes away with the capability rather than lingering from the last one.
    refreshNbControls();
}

void VfoWidget::refreshNbControls()
{
    if (!m_nbBtn || !m_nbFillContainer || !m_nbFillCombo)
        return;
    const AetherSDR::NoiseBlankerKind kind =
        m_slice ? m_slice->nbKind() : AetherSDR::NoiseBlankerKind::Off;
    const bool advanced = kind == AetherSDR::NoiseBlankerKind::Advanced;
    // The label is the state readout for the cycle.
    m_nbBtn->setText(advanced ? QStringLiteral("NB2") : QStringLiteral("NB"));
    m_nbBtn->setAccessibleName(advanced ? QStringLiteral("Noise blanker 2")
                                        : QStringLiteral("Noise blanker"));
    // objectName stays fixed: the bridge addresses the button by it. The fill
    // row also follows m_nbModeOk, since the NB button hides in FM.
    const bool showFill = advanced && m_hasHostNoiseBlanker && m_nbModeOk;
    // A visibility change must refit the DSP tab, whose height is pinned to its
    // size hint; queued, as setDspLevelTarget() does, so the row is laid out first.
    const bool visibilityChanged = m_nbFillContainer->isHidden() == showFill;
    m_nbFillContainer->setVisible(showFill);
    const int index = m_slice ? static_cast<int>(m_slice->nbFill())
                              : static_cast<int>(AetherSDR::kDefaultNoiseBlankerFill);
    if (m_nbFillCombo->currentIndex() != index) {
        QSignalBlocker sb(m_nbFillCombo);
        m_nbFillCombo->setCurrentIndex(index);
    }
    if (visibilityChanged && m_activeTab == 1 && m_tabStack && m_tabStack->isVisible()) {
        QTimer::singleShot(0, this, [this] { relayoutToCurrentContent(); });
    }
}

void VfoWidget::setHasExtendedDsp(bool has)
{
    if (m_hasExtendedDsp == has)
        return;
    m_hasExtendedDsp = has;
    // The model status that gates the extended firmware filters (NRS/RNN/NRF)
    // can arrive AFTER the slice's initial DSP layout — e.g. a GUIClientID
    // session restore pushes the slice first, then the `model` status arrives
    // and MainWindow re-pushes this flag. Without a refresh here the flag flips
    // but the buttons stay hidden until the next mode change (the 8600 symptom,
    // #2177 follow-up). Re-evaluate their visibility now. Until a slice is set,
    // setSlice()/syncFromSlice() will read the flag on their own.
    if (!m_slice)
        return;
    updateExtendedDspVisibility();
    relayoutDspGrid();
}

// Accent the ADSP launcher when any client-side NR module is active (#3800).
// The client modules (NR2 / NR4 / MNR / BNR / DFNR / RN2) live behind this
// button, so without a cue here the only way to tell one is on is to reopen the
// applet. We mirror the green "active" look the radio-side toggles get, and
// fold the state into the accessible name so screen readers — and the agent
// automation bridge — can read it without a screenshot.
void VfoWidget::setAetherDspActive(bool active)
{
    if (m_aetherDspActive == active)
        return;
    m_aetherDspActive = active;
    if (!m_aetherDspBtn)
        return;
    AetherSDR::ButtonStyles::apply(m_aetherDspBtn, active ? "vfo.dsp.active" : "vfo.dsp");
    m_aetherDspBtn->setAccessibleName(active ? QStringLiteral("AetherRX (NR active)")
                                             : QStringLiteral("AetherRX"));
    updateDspTabAccent();
}

// ── VFO marker display prefs (#1526, #5570) ─────────────────────────────────

namespace {
int normalizedMarkerWidth(int widthPx)
{
    return VfoDisplayDefaults::normalizeMarkerWidth(widthPx);
}
} // namespace

// The global defaults live in VfoDisplayDefaults (one owned config object,
// Principle V). These thin forwarders keep the existing VfoWidget:: call sites
// — the View menu and loadDisplayPrefs() — unchanged.
int VfoWidget::defaultMarkerWidth()
{
    return VfoDisplayDefaults::markerWidth();
}

bool VfoWidget::defaultFilterEdgesHidden()
{
    return VfoDisplayDefaults::filterEdgesHidden();
}

void VfoWidget::setDefaultMarkerWidth(int widthPx)
{
    VfoDisplayDefaults::setMarkerWidth(widthPx);
}

void VfoWidget::setDefaultFilterEdgesHidden(bool hide)
{
    VfoDisplayDefaults::setFilterEdgesHidden(hide);
}

void VfoWidget::setMarkerWidth(int widthPx, bool persist)
{
    // Snap to one of the supported states: 0 (off), 1, 3.
    widthPx = normalizedMarkerWidth(widthPx);

    if (m_markerWidth != widthPx) {
        m_markerWidth = widthPx;
        if (persist) {
            saveMarkerWidthPref();
        }
        emit markerStyleChanged(m_markerWidth, m_filterEdgesHidden);
    }
    if (m_markerThicknessBtn) {
        const QString label = (widthPx == 0) ? QStringLiteral("Marker: Off")
                            : QStringLiteral("Marker: %1px").arg(widthPx);
        m_markerThicknessBtn->setText(label);
    }
}

void VfoWidget::setFilterEdgesHidden(bool hide, bool persist)
{
    if (m_filterEdgesHidden != hide) {
        m_filterEdgesHidden = hide;
        if (persist) {
            saveFilterEdgesPref();
        }
        emit markerStyleChanged(m_markerWidth, m_filterEdgesHidden);
    }
    if (m_edgesBtn) m_edgesBtn->setChecked(!hide);
}

void VfoWidget::loadDisplayPrefs()
{
    if (!m_slice) return;
    auto& s = AppSettings::instance();
    const QString keyW = QStringLiteral("Slice%1_MarkerWidth").arg(m_slice->sliceId());
    const QString keyT = QStringLiteral("Slice%1_MarkerThin").arg(m_slice->sliceId());
    const QString keyH = QStringLiteral("Slice%1_FilterEdgesHidden").arg(m_slice->sliceId());
    if (s.contains(keyW)) {
        m_markerWidth = s.value(keyW, "1").toString().toInt();
    } else if (s.contains(keyT)) {
        // Migrate from the old MarkerThin bool: True (thin) → 1, False (thick) → 3.
        m_markerWidth = (s.value(keyT, "False").toString() == "True") ? 1 : 3;
        s.remove(keyT);
    } else {
        m_markerWidth = defaultMarkerWidth();
    }
    if (m_markerWidth != 0 && m_markerWidth != 1 && m_markerWidth != 3)
        m_markerWidth = 1;
    m_filterEdgesHidden = s.contains(keyH)
        ? s.value(keyH, "False").toString() == "True"
        : defaultFilterEdgesHidden();
}

// Each property is written on its own. Writing both would turn a global
// default the operator applied from View into a per-slice override for the
// *other* property: the menu applies without persisting, so the value sits in
// m_markerWidth / m_filterEdgesHidden until some unrelated flag button saves
// and silently pins it. A slice must only stop following a global default for
// the property the operator actually changed on that slice.
void VfoWidget::saveMarkerWidthPref()
{
    if (!m_slice) return;
    auto& s = AppSettings::instance();
    s.setValue(QStringLiteral("Slice%1_MarkerWidth").arg(m_slice->sliceId()),
               QString::number(m_markerWidth));
    s.save();
}

void VfoWidget::saveFilterEdgesPref()
{
    if (!m_slice) return;
    auto& s = AppSettings::instance();
    s.setValue(QStringLiteral("Slice%1_FilterEdgesHidden").arg(m_slice->sliceId()),
               m_filterEdgesHidden ? "True" : "False");
    s.save();
}

// Adaptive RX filter config persistence + control group moved to the reusable
// AdaptiveFilterControls (shared with the RX applet). The filter edges themselves
// stay radio-authoritative and are never persisted (Principle III). RFC #3878.

void VfoWidget::setEscLevel(float dbm)
{
    m_escLevelDbm = dbm;
    if (m_escDbmLbl)
        m_escDbmLbl->setText(QString("%1 dBm").arg(dbm, 0, 'f', 0));
    if (m_escMeterBar)
        m_escMeterBar->update();
}

void VfoWidget::setAfGain(int pct)
{
    if (m_afGainSlider) {
        m_updatingFromModel = true;
        m_afGainSlider->setValue(pct);
        m_updatingFromModel = false;
    }
}

void VfoWidget::updatePosition(int vfoX, int specTop, FlagDir dir)
{
    const int w = width();
    const bool defaultOnLeft = !m_slice || defaultFlagOnLeftForMode(m_slice->mode());
    const int parentW = parentWidget() ? parentWidget()->width() : 0;
    const FlagPlacement placement = placementForMarker(
        vfoX, specTop, w, height(), parentW, dir, defaultOnLeft);
    const bool onLeft = placement.onLeft;

    // Skip all moves if position unchanged — prevents repaint cascade on QRhiWidget
    const QPoint newPos = placement.rect.topLeft();
    if (pos() == newPos && m_lastOnLeft == onLeft)
        return;
    m_lastOnLeft = onLeft;

    move(newPos);
    syncShadowGeometry();
    syncFdvTextGeometry();   // build 338

    // The value labels (drawn by the spectrum's above-flags layer) are anchored to
    // this flag — repaint them as it pans. Only when labels are actually shown.
    if (m_smartMtr && !m_collapsed
        && MeterViewController::instance().showValues()
            != DisplaySettings::MeterValues::None)
        emit smartMtrLabelsChanged();

    // Position close/lock/record/play buttons stacked vertically on the side opposite the marker
    if (m_closeSliceBtn && m_lockVfoBtn) {
        const int btnSize = 20;
        const int gap = 2;
        int btnX;
        if (onLeft)
            btnX = newPos.x() - btnSize - gap;  // left of VFO widget
        else
            btnX = newPos.x() + w + gap;        // right of VFO widget

        int btnY = newPos.y();
        if (!m_collapsed) {
            m_closeSliceBtn->move(btnX, btnY);
            btnY += btnSize + gap;

            m_lockVfoBtn->move(btnX, btnY);
            btnY += btnSize + gap;

            if (m_recordBtn) {
                m_recordBtn->move(btnX, btnY);
                btnY += btnSize + gap;
            }
            if (m_playBtn) {
                m_playBtn->move(btnX, btnY);
            }
        }
    }

    // Position collapsed frequency label next to the collapsed widget
    placeCollapsedLabels();   // build 547
}

void VfoWidget::syncShadowGeometry()
{
    QWidget* flagParent = parentWidget();
    if (!flagParent) {
        return;
    }

    auto* shadow = static_cast<FlagShadow*>(m_shadowWidget.data());
    if (!shadow) {
        shadow = new FlagShadow(flagParent);
        m_shadowWidget = shadow;
    } else if (shadow->parentWidget() != flagParent) {
        shadow->setParent(flagParent);
    }

    shadow->setFlagGeometry(geometry());
    shadow->stackUnder(this);
    shadow->setVisible(isVisible());
}

void VfoWidget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    syncShadowGeometry();
    syncFdvTextGeometry();
}

void VfoWidget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    syncShadowGeometry();
    syncFdvTextGeometry();
}

// ANAN fork build 338 (operator, 13.11: "a field for the short text received,
// fixed to the bottom of the flag; when the options open and the flag grows
// it must stay at the bottom"). MicronSDR shows these 8 characters (the RADE
// callsign of the end-of-over frame / the reliable text of 1600, 700D, 700E:
// fdv_status().callsign) on its S-meter. Placed from the flag's own move,
// resize and show, so it follows every change of the flag's height.
void VfoWidget::syncFdvTextGeometry()
{
    QWidget* flagParent = parentWidget();
    const bool on = m_fdvTextOn && flagParent && isVisible() && !m_collapsed;
    if (!on) {
        if (m_fdvTextLabel)
            m_fdvTextLabel->hide();
        return;
    }
    if (!m_fdvTextLabel) {
        m_fdvTextLabel = new QLabel(flagParent);
        m_fdvTextLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        m_fdvTextLabel->setAlignment(Qt::AlignCenter);
        m_fdvTextLabel->setTextFormat(Qt::RichText);
        m_fdvTextLabel->setToolTip(tr("FreeDV: the callsign received (up to 8 characters)"));
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_fdvTextLabel,
            // Build 342: a full frame, the flag's own background (paintEvent).
            "QLabel { background: #0a0a14; border: 1px solid {{color.accent}};"
            " font-size: 13px; font-weight: bold; padding: 0; margin: 0; }");
    } else if (m_fdvTextLabel->parentWidget() != flagParent) {
        m_fdvTextLabel->setParent(flagParent);
    }
    const QString shown = m_fdvText.isEmpty()
        ? QStringLiteral("<span style='color:#607080'>RX text</span>")
        : QStringLiteral("<span style='color:#00ff88; font-family:Consolas,monospace'>%1</span>")
              .arg(m_fdvText.toHtmlEscaped());
    if (m_fdvTextLabel->text() != shown)
        m_fdvTextLabel->setText(shown);
    m_fdvTextLabel->setGeometry(x(), y() + height(), width(), 20);
    m_fdvTextLabel->show();
    m_fdvTextLabel->raise();
}

void VfoWidget::hideEvent(QHideEvent* event)
{
    releaseTransmitFrequencyCheck();
    if (m_shadowWidget) {
        m_shadowWidget->hide();
    }
    if (m_fdvTextLabel)
        m_fdvTextLabel->hide();
    QWidget::hideEvent(event);
}

// ── S-Meter bar (custom paint) ────────────────────────────────────────────────

void VfoWidget::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    // Opaque dark background so passband shading doesn't bleed through
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0x0a, 0x0a, 0x14));
    p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 3, 3);

    // Subtle white overlay for depth
    p.setPen(QColor(255, 255, 255, 13));
    p.setBrush(QColor(255, 255, 255, 13));
    p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 3, 3);

    if (m_collapsed) {
        // ── Collapsed mode: draw slice badge and TX badge via painter ──────
        const int badgeSize = 20;
        const int margin = (width() - badgeSize) / 2;
        int yPos = 4;

        // Slice letter badge
        int sliceId = m_slice ? m_slice->sliceId() : 0;
        QRect badgeRect(margin, yPos, badgeSize, badgeSize);
        const QString rl = m_slice ? m_slice->letter() : QString();
        const int colourIdx = m_vfoNameColour >= 0
            ? m_vfoNameColour : SliceLabel::displayColorIndex(sliceId, rl);
        p.setBrush(SliceColorManager::instance().activeColor(colourIdx));
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(badgeRect, 3, 3);

        QFont badgeFont = p.font();
        badgeFont.setPixelSize(11);
        badgeFont.setBold(true);
        p.setFont(badgeFont);
        p.setPen(QColor(0, 0, 0));
        // Display follows the SliceLetterDisplay AppSettings option
        // (#2606): "Global" → plain global letter; "RadioIndexed" → the
        // per-client letter with a global-slice-id subscript.
        const QString radioLetter = m_slice ? m_slice->letter() : QString();
        if (!m_vfoName.isEmpty())   // build 472: a split pair's VFO name
            p.drawText(badgeRect, Qt::AlignCenter, m_vfoName);
        else
            SliceLabel::drawSliceBadge(p, badgeRect, sliceId, radioLetter);

        yPos += badgeSize + 2;

        // TX badge
        bool isTx = m_slice && m_slice->isTxSlice();
        QRect txRect(margin, yPos, badgeSize, 16);
        p.setPen(Qt::NoPen);
        p.setBrush(isTx ? QColor(0xcc, 0x00, 0x00) : QColor(0x40, 0x40, 0x40));
        p.drawRoundedRect(txRect, 2, 2);

        QFont txFont = p.font();
        txFont.setPixelSize(10);
        txFont.setBold(true);
        p.setFont(txFont);
        p.setPen(isTx ? QColor(0xff, 0xff, 0xff) : QColor(0x80, 0x80, 0x80));
        p.drawText(txRect, Qt::AlignCenter, "TX");

        return;  // skip S-meter painting
    }

    p.setRenderHint(QPainter::Antialiasing, false);

    // When the meter-view selector is open, underline the meter strip in the
    // tab-active accent (#00b4d8).  Unlike the straight tab underline, this one
    // is a flat line whose ends hook gently upward (a shallow concave-up curve)
    // for a distinct, finished look. (#SmartMTR)
    if (m_meterStack && m_meterMenuRow && m_meterMenuOpen) {
        const QRect g = m_meterStack->geometry();
        // Baseline below the content actually shown: the S-meter's scale labels
        // overflow the 22px strip, so anchor below them; SmartMTR is contained,
        // so anchor at the widget bottom.  The underline-room spacer guarantees
        // this clears the tab row regardless of indicator height. (#SmartMTR)
        const qreal rise   = 2.0;              // how far the ends curve up (tiny)
        const qreal curveW = 5.0;              // horizontal span of each hook
        const qreal penW   = 2.0;              // accent stroke width
        // SmartMTR's meter is an OPAQUE child widget (SmartMtrWidget) that repaints
        // its whole rect, so any underline pixel at/above g.bottom() — including the
        // upward-hooked ends, which reach rise+penW/2 above the flat baseline — gets
        // painted over by the child and reads as "cut". Drop the baseline so even the
        // raised tips clear g.bottom() by 1px; the underline-room spacer (grown to
        // match in SmartMTR mode, see applyMeterView) keeps the flat baseline off the
        // tab row. The standard S-meter page is transparent (its bar is painted by
        // us), so its underline anchors over the overflowing scale labels as before.
        const qreal yBase = m_smartMtr
            ? g.bottom() + rise + penW / 2.0 + 1.0
            : meterBarRect().y() + 20.0;
        const qreal xL = g.x();
        const qreal xR = g.x() + g.width();

        QPainterPath underline;
        underline.moveTo(xL, yBase - rise);              // raised left tip
        underline.quadTo(xL, yBase, xL + curveW, yBase); // hook down to the flat
        underline.lineTo(xR - curveW, yBase);            // flat middle
        underline.quadTo(xR, yBase, xR, yBase - rise);   // hook up to raised right tip

        const bool prevAA = p.testRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::Antialiasing, true);
        QPen underPen(QColor(0x00, 0xb4, 0xd8), penW);
        underPen.setCapStyle(Qt::RoundCap);
        p.setPen(underPen);
        p.setBrush(Qt::NoBrush);
        p.drawPath(underline);
        p.setRenderHint(QPainter::Antialiasing, prevAA);
    }

    // SmartMTR view: the SmartMtrWidget page covers the meter strip, so skip
    // the painted S-meter bar entirely.
    if (m_smartMtr) {
        return;
    }

    // Bar rect: drawn in the S-meter row (75% left portion).  Derived from the
    // dBm label's position mapped into widget coords so it stays correct now
    // that the label lives inside the stacked meter page.
    const QRect bar = meterBarRect();
    const int barX = bar.x();
    const int barW = bar.width();
    const int barY = bar.y();
    const int barH = bar.height();

    // Background
    p.fillRect(barX, barY, barW, barH, QColor(0x10, 0x18, 0x20));

    const int s9X = barX + barW * 60 / 100;  // S9 boundary pixel

    // Signal fill.
    const int fillW = static_cast<int>(m_signalMeterFraction * barW);

    if (fillW > 0) {
        QLinearGradient grad(barX, 0, barX + barW, 0);
        grad.setColorAt(0.00, QColor(0x00, 0x90, 0x30));  // dark green
        grad.setColorAt(0.30, QColor(0x00, 0xc0, 0x40));  // green
        grad.setColorAt(0.50, QColor(0xd4, 0xc0, 0x00));  // yellow
        grad.setColorAt(0.70, QColor(0xdd, 0x14, 0x00));  // red
        grad.setColorAt(0.85, QColor(0xff, 0x00, 0x00));  // bright red
        grad.setColorAt(1.00, QColor(0xff, 0x00, 0x00));  // bright red
        p.fillRect(barX, barY, fillW, barH, grad);
    }

    // ── Scale bar with tick marks below the S-meter ────────────────────────
    const int scaleY = barY + barH + 2;
    const int tickH  = 3;

    if (m_relativeSignal) {
        p.setPen(ThemeManager::instance().color(this, "color.text.secondary"));
        p.drawLine(barX, scaleY, barX + barW, scaleY);
        QFont font = p.font(); font.setPixelSize(7); p.setFont(font);
        for (int db = -120; db <= 0; db += 30) {
            const int x = barX + (db + 120) * barW / 120;
            p.drawLine(x, scaleY, x, scaleY + tickH);
            p.drawText(x - (db == 0 ? 4 : 8), scaleY + tickH + 7, QString::number(db));
        }
        return;
    }
    // Horizontal line: blue from start to S9, red from S9 to end.
    p.setPen(QColor(0x30, 0x80, 0xff));
    p.drawLine(barX, scaleY, s9X, scaleY);
    p.setPen(QColor(0xd0, 0x20, 0x20));
    p.drawLine(s9X, scaleY, barX + barW, scaleY);

    p.setPen(QColor(0x30, 0x80, 0xff));
    for (int s = 1; s <= 9; s += 2) {
        float sf = static_cast<float>(s - 1) / 8.0f * 0.6f;
        int tx = barX + static_cast<int>(sf * barW);
        int h = (s == 9) ? tickH + 1 : tickH;
        p.drawLine(tx, scaleY, tx, scaleY + h);
    }

    p.setPen(QColor(0xd0, 0x20, 0x20));
    for (float sf : {0.6f + (20.0f / 60.0f) * 0.4f,
                     0.6f + (40.0f / 60.0f) * 0.4f}) {
        int tx = barX + static_cast<int>(sf * barW);
        p.drawLine(tx, scaleY, tx, scaleY + tickH);
    }

    // Scale labels
    QFont scaleFont = p.font();
    scaleFont.setPixelSize(7);
    scaleFont.setBold(true);
    p.setFont(scaleFont);

    const int lblY = scaleY + tickH + 7;

    p.setPen(QColor(0x30, 0x80, 0xff));
    for (int s : {1, 3, 5, 7, 9}) {
        float sf = static_cast<float>(s - 1) / 8.0f * 0.6f;
        int tx = barX + static_cast<int>(sf * barW);
        p.drawText(tx - 3, lblY, QString::number(s));
    }

    p.setPen(QColor(0xd0, 0x20, 0x20));
    for (const auto& label : {std::pair<float, QString>{
                                  0.6f + (20.0f / 60.0f) * 0.4f,
                                  QStringLiteral("+20")},
                              std::pair<float, QString>{
                                  0.6f + (40.0f / 60.0f) * 0.4f,
                                  QStringLiteral("+40")}}) {
        int tx = barX + static_cast<int>(label.first * barW);
        p.drawText(tx - 6, lblY, label.second);
    }

}

// ── Meter view (S-Meter / SmartMTR) ─────────────────────────────────────────────

// Geometry of the painted S-meter bar, in VfoWidget coordinates.  The bar sits
// in the left 75% of the meter strip, vertically centred on the dBm label —
// mapped into widget coords so it tracks the label inside the stacked page.
QRect VfoWidget::meterBarRect() const
{
    const int barX = 6;
    const int barW = (width() - 12) * 3 / 4;  // 75% of widget width
    const int barH = 6;
    // Original anchor (restored): the bar sits at the dBm label's vertical
    // centre.  The label is now nested in the stacked page, so map its position
    // into widget coordinates — this reproduces the pre-SmartMTR bar position
    // exactly. (#SmartMTR)
    int barY = barH;
    if (m_dbmLabel) {
        barY = m_dbmLabel->mapTo(this, QPoint(0, 0)).y()
             + (m_dbmLabel->height() - barH) / 2;
    }
    return QRect(barX, barY, barW, barH);
}

// Apply the global meter-view choice: switch the stacked page, sync the inline
// selector buttons, and repaint.
void VfoWidget::applyMeterView(bool smartMtr)
{
    m_smartMtr = smartMtr;
    updateSignalMeterTarget();
    if (m_meterStack) {
        m_meterStack->setCurrentIndex(smartMtr ? 1 : 0);
    }
    // The curved meter-strip underline (painted in paintEvent) needs more vertical
    // room in SmartMTR mode: its baseline sits below the opaque meter child so the
    // hooks aren't clipped, which drops the stroke ~3px lower than the S-meter case.
    // Size the underline-room spacer to contain it per mode. (#SmartMTR)
    if (m_meterUnderlineRoom) {
        m_meterUnderlineRoom->setFixedHeight(smartMtr ? 5 : 3);
    }
    syncMeterMenuButtons();
    syncSmartMtrSettingsState();  // options are SmartMTR-only → enable/disable
    pushSmartMtrOptions();  // refresh extremes + label-overlay visibility for the view
    pushSmartMtrInput();    // re-seed the meter from the last level on switch-in
                            // (no-ops while S-meter is selected — see the gate there)
    // Resize via relayoutToCurrentContent() (clears the post-#3706 fixed-height
    // clamp before re-pinning) — a bare adjustSize() can't grow the flag for the
    // taller SmartMTR page. (#SmartMTR)
    relayoutToCurrentContent();
    update();  // repaint the painted S-meter bar (or clear it)
    // Recomposite over the GPU spectrum so the switched meter is visible while
    // the menu stays open (QRhiWidget — see mousePressEvent). (#SmartMTR)
    if (QWidget* p = parentWidget()) {
        p->update();
    }
}

// Reflect the current meter-view choice on the inline selector buttons.  The
// selected one is checked → enabled-filter (blue) style; the other is the
// plain DSP-toggle look.
void VfoWidget::syncMeterMenuButtons()
{
    if (m_sMeterOptBtn) {
        m_sMeterOptBtn->setChecked(!m_smartMtr);
    }
    if (m_smartMtrOptBtn) {
        m_smartMtrOptBtn->setChecked(m_smartMtr);
    }
}

// Enable/disable the SmartMTR-only options to match the current state:
//   • everything is disabled unless the SmartMTR view is selected;
//   • "Extremes speed" is further gated on "Show extremes" being checked;
//   • with "Show extremes" off, "Show values" can't stay on Extremes — it
//     snaps back to None.
void VfoWidget::syncSmartMtrSettingsState()
{
    const bool smart = m_smartMtr;  // options apply to SmartMTR only
    const bool showExt = m_showExtremesChk && m_showExtremesChk->isChecked();

    // Disable inapplicable select rows as a unit: the label + combo dim via their
    // :disabled stylesheet (render()-compatible, so they stay dimmed rather than
    // blank when the flag is rasterized into a GPU sprite — unlike the old
    // QGraphicsOpacityEffect, which render() can't draw).
    const bool speedEnabled = smart && showExt;
    if (m_speedRow) {
        m_speedRow->setEnabled(speedEnabled);
    }
    if (m_valuesRow) {
        m_valuesRow->setEnabled(smart);
    }
    if (m_txMeterRow) {
        m_txMeterRow->setEnabled(smart);
    }

    if (m_showExtremesChk) {
        m_showExtremesChk->setEnabled(smart);
    }
    if (m_extremesSpeedCmb) {
        m_extremesSpeedCmb->setEnabled(speedEnabled);
    }
    if (m_txMeterCmb) {
        m_txMeterCmb->setEnabled(smart);
    }
    if (m_showTxMeterTypeChk) {
        // The meter-type label only means something with a TX meter active, so
        // disable it for None (and whenever the standard S-meter is selected).
        m_showTxMeterTypeChk->setEnabled(
            smart
            && MeterViewController::instance().txMeter()
                   != DisplaySettings::TxMeter::None);
    }
    if (m_showValuesCmb) {
        m_showValuesCmb->setEnabled(smart);
        // The "Extremes" value is meaningless without the extremes markers, so
        // hide it from the dropdown entirely while "Show extremes" is off (the
        // combo's view stylesheet forces every item to the primary text colour,
        // so a merely-disabled item wouldn't read as disabled).  Also clear its
        // flags as a fallback for styles that ignore row-hiding.
        const int extremesIdx =
            m_showValuesCmb->findData(int(DisplaySettings::MeterValues::Extremes));
        if (extremesIdx >= 0) {
            if (auto* view = qobject_cast<QListView*>(m_showValuesCmb->view())) {
                view->setRowHidden(extremesIdx, !showExt);
            }
            // Flags role (Qt::UserRole - 1): invalid QVariant = default
            // (enabled), 0 = no flags (disabled/unselectable).
            m_showValuesCmb->setItemData(
                extremesIdx, showExt ? QVariant() : QVariant(0),
                Qt::UserRole - 1);
        }
        // ...and if it was the current choice, snap back to None.
        if (!showExt && m_showValuesCmb->currentIndex() == extremesIdx) {
            const int noneIdx =
                m_showValuesCmb->findData(int(DisplaySettings::MeterValues::None));
            if (noneIdx >= 0) {
                m_showValuesCmb->setCurrentIndex(noneIdx);  // persists via signal
            }
        }
    }
}

void VfoWidget::syncSmartMtrSettingsControls()
{
    // The meter options are global + live, but the per-flag control widgets are
    // only seeded once at build and updated by local interaction. When another
    // open flag changes a setting, re-seed this flag's controls from the
    // (cached) MeterViewController so they don't show a stale value. Block
    // signals so this re-seed doesn't echo back into the controller.
    auto& mv = MeterViewController::instance();
    if (m_showExtremesChk) {
        const QSignalBlocker b(m_showExtremesChk);
        m_showExtremesChk->setChecked(mv.showExtremes());
    }
    if (m_extremesSpeedCmb) {
        const QSignalBlocker b(m_extremesSpeedCmb);
        m_extremesSpeedCmb->setCurrentIndex(
            m_extremesSpeedCmb->findData(int(mv.extremesSpeed())));
    }
    if (m_showValuesCmb) {
        const QSignalBlocker b(m_showValuesCmb);
        m_showValuesCmb->setCurrentIndex(
            m_showValuesCmb->findData(int(mv.showValues())));
    }
    if (m_txMeterCmb) {
        const QSignalBlocker b(m_txMeterCmb);
        m_txMeterCmb->setCurrentIndex(m_txMeterCmb->findData(int(mv.txMeter())));
    }
    if (m_showTxMeterTypeChk) {
        const QSignalBlocker b(m_showTxMeterTypeChk);
        m_showTxMeterTypeChk->setChecked(mv.showTxMeterType());
    }
    syncSmartMtrSettingsState();  // re-evaluate enable/disable for the new state
}

// ── Signal level ──────────────────────────────────────────────────────────────

void VfoWidget::setSignalLevel(float dbm)
{
    if (m_relativeSignal) { m_dbmLabel->setAccessibleDescription({}); }
    m_relativeSignal = false;
    m_receiveMeterReadingActive = false;
    m_signalDbm = dbm;
    m_signalHasDbm = true; // FLEX always delivers a calibrated dBm reading
    m_dbmLabel->setText(QString("%1 dBm").arg(static_cast<int>(dbm)));
    m_dbmLabel->setAccessibleName("Signal level dBm");
    updateSignalMeterTarget();
    pushSmartMtrInput();
}

void VfoWidget::setRelativeSignalLevel(std::optional<float> dbfs, const QString& unavailableReason)
{
    const bool valid = unavailableReason.isEmpty() && dbfs && std::isfinite(*dbfs);
    if (m_relativeSignal && !m_relativeSignalValid && !valid
        && m_relativeUnavailableReason == unavailableReason) { return; }
    m_relativeUnavailableReason = unavailableReason;
    m_relativeSignal = true;
    m_relativeSignalValid = valid;
    m_receiveMeterReadingActive = false;
    m_signalHasDbm = false;
    m_signalDbm = m_relativeSignalValid ? *dbfs : -120.0f;
    m_dbmLabel->setText(m_relativeSignalValid
        ? tr("%1 dBFS").arg(m_signalDbm, 0, 'f', 0) : (unavailableReason.isEmpty() ? tr("— dBFS") : tr("Meters off")));
    m_dbmLabel->setAccessibleName(tr("Relative RF level dBFS"));
    m_dbmLabel->setAccessibleDescription(unavailableReason.isEmpty()
        ? tr("Peak FFT bin in the receive passband, uncalibrated; not dBm or audio level") : unavailableReason);
    updateSignalMeterTarget();
    pushSmartMtrInput();
}

// SmartMTR feed: choose signal vs mic by TX state and push the input. The
// canonical ranges match the per-kind configs in SmartMtrConfig.cpp.
void VfoWidget::pushSmartMtrInput()
{
    // Skip while the S-meter view is shown: feeding the hidden SmartMtrWidget
    // would run its ballistics + restart the 120 Hz animation timer on every
    // meter packet, for every flag, for users who never enable SmartMTR — the
    // page never paints. applyMeterView() re-seeds it on switch-in.
    if (!m_smartMtrWidget || !m_smartMtr)
        return;

    MeterInput in;
    // On TX, swap to the operator-selected TX meter for the duration of the
    // transmission; otherwise (RX, or TX meter == None) stay on the RX signal
    // scale. The selection is global, owned by MeterViewController.
    const bool txActive = m_transmitting && m_slice && m_slice->isTxSlice();
    const DisplaySettings::TxMeter txMeter =
        MeterViewController::instance().txMeter();
    if (txActive && txMeter != DisplaySettings::TxMeter::None) {
        switch (txMeter) {
        case DisplaySettings::TxMeter::MicLevel:
            in.kind = MeterKind::MicLevel;
            in.value = m_micDbfs;
            in.min = -40.0; // dBFS — scale start
            in.max = 0.0;   // dBFS — full scale / clip (linear scale)
            // Peak marker is the radio's separate MICPEAK stat, not a window max.
            in.hasPeak = true;
            in.peak = m_micPeakDbfs;
            break;
        case DisplaySettings::TxMeter::SWR:
            in.kind = MeterKind::SWR;
            in.value = m_swr;
            in.min = 1.0; // 1:1 match
            in.max = 3.0; // top of the nonlinear scale
            // No radio peak stat for SWR — the widget's window envelope marks the
            // worst excursion (hasPeak stays false).
            break;
        case DisplaySettings::TxMeter::Power:
            in.kind = MeterKind::Power;
            in.value = m_fwdPowerW;
            in.min = 0.0;
            in.max = txPowerFullScaleW(); // radio-aware: rated power x headroom
            // Peak marker uses the sliding-window envelope (hasPeak left false), so
            // it holds the recent max and decays slowly like the signal meter's
            // peak, rather than tracking the instantaneous sample tightly. (mic's
            // external peak only decays slowly because its source — the radio's
            // MICPEAK — is itself a held stat; forward power has no such held peak.)
            break;
        case DisplaySettings::TxMeter::Compression: {
            in.kind = MeterKind::Compression;
            in.min = -25.0; // dB — max compression (full, scale start)
            in.max = 0.0;   // dB — no compression (empty, scale end)
            // Compression only reads true while transmitting with the speech
            // processor engaged; otherwise (incl. the quiescent TX-chain meters
            // some radios publish) park at 0. Mirrors PhoneCwApplet's gate; the
            // m_transmitting/isTxSlice check above covers the transmitting half.
            // The radio reports a positive amount — negate onto the -25..0
            // gain-reduction face (the config draws it as a reversed fill).
            const bool active = m_txModel && m_txModel->speechProcessorEnable();
            in.value = active ? -m_compPeakDb : 0.0;
            break;
        }
        case DisplaySettings::TxMeter::Alc:
            // ANAN fork build 1009 (operator, 06.12: "ALC among the flag's
            // SmartMTR transmit meters, working as on the multi meter"): the
            // post-ALC peak on -20..0 dBFS (AnanMultiMeterWidget's ALC row),
            // and the ALC's gain as the green line back from 0.
            in.kind = MeterKind::Alc;
            in.min = -20.0;
            in.max = 0.0;
            in.value = std::clamp(double(m_alcDbfs), -20.0, 0.0);
            in.hasGain = std::isfinite(m_alcGainDb);
            in.gain = in.hasGain ? std::min(0.0, double(m_alcGainDb)) : 0.0;
            break;
        case DisplaySettings::TxMeter::None:
            break; // guarded above; keeps the switch exhaustive
        }
        in.hasValue = true;
    } else {
        in.kind = m_relativeSignal ? MeterKind::RelativeSignal : MeterKind::Signal;
        in.value = m_signalDbm;
        in.min = -127.0; // dBm: S0
        in.max = -13.0;  // dBm: S9+60
        // No calibrated dBm (e.g. a KiwiSDR slice without a real meter): drive
        // the needle to its no-data state instead of pegging the hardcoded S0.
        // The widget parks/fades the indicator and suppresses the value labels
        // when hasValue is false, matching the "Meter ---" dBm label.
        in.hasValue = m_signalHasDbm;
        if (m_relativeSignal) {
            in.min = -120; in.max = 0; in.hasValue = m_relativeSignalValid;
        }
    }
    m_smartMtrWidget->setMeterInput(in, m_relativeSignal ? m_relativeUnavailableReason : QString());
    // Builds 562, 563: the numbers' source (see smartMtrValueTick()).
    if (in.hasValue && (in.kind == MeterKind::Signal || in.kind == MeterKind::RelativeSignal)
        && !(in.value <= m_smartValWindowMax))
        m_smartValWindowMax = in.value;
}

void VfoWidget::pushSmartMtrOptions()
{
    if (!m_smartMtrWidget)
        return;
    auto& mv = MeterViewController::instance();
    const bool show = mv.showExtremes();

    SmartMtrWidget::ExtremesSpeed speed = SmartMtrWidget::ExtremesSpeed::Medium;
    switch (mv.extremesSpeed()) {
    case DisplaySettings::ExtremesSpeed::Slow:
        speed = SmartMtrWidget::ExtremesSpeed::Slow;
        break;
    case DisplaySettings::ExtremesSpeed::Fast:
        speed = SmartMtrWidget::ExtremesSpeed::Fast;
        break;
    case DisplaySettings::ExtremesSpeed::Medium:
        break;
    }

    SmartMtrWidget::MeterValues values = SmartMtrWidget::MeterValues::None;
    switch (mv.showValues()) {
    case DisplaySettings::MeterValues::Signal:
        values = SmartMtrWidget::MeterValues::Signal;
        break;
    case DisplaySettings::MeterValues::Extremes:
        values = SmartMtrWidget::MeterValues::Extremes;
        break;
    case DisplaySettings::MeterValues::None:
        break;
    }

    m_smartMtrWidget->setExtremesOptions(show, speed, values);
    m_smartMtrWidget->setShowTypeLabel(mv.showTxMeterType());
    updateSmartMtrValueText();   // build 545
    emit smartMtrLabelsChanged(); // clears what the spectrum drew before
}

// Build 545: the SmartMTR numbers, left of the frequency. Two lines, as they
// were under the flag: the S unit over the dBm. With the extremes shown, the
// maximum.
void VfoWidget::updateSmartMtrValueText()
{
    if (!m_smartMtrValueLabel)
        return;
    // Builds 562, 563: the level is the 0.5 s peak of the S-meter stream
    // (smartMtrValueTick()), no longer the needle's position or its extremes.
    QString sUnit, level;
    const double opacity = 1.0;
    if (txValuesShown()) {
        // ANAN fork build 675 (operator, 24.11): while this flag transmits,
        // the place of the S unit and the level shows the forward power
        // (tenths of a watt below 10 W, whole watts from 10 W) over the SWR
        // ("SWR 2.0:1"); the collapsed flag shows them in one line under its
        // frequency, as on receive.
        if (std::isfinite(m_txValPowerW)) {
            const double w = std::max(0.0, m_txValPowerW);
            sUnit = (w < 9.95) ? QString::number(w, 'f', 1) + QStringLiteral(" W")
                               : QString::number(std::lround(w)) + QStringLiteral(" W");
        }
        // Build 676 (operator, 24.11: "when the power is low and the SWR
        // cannot be measured the SWR line vanishes -- it must read
        // SWR __:_"). An SWR absent for the whole 0.5 s (the radio's
        // txMeters say it is not valid) shows that placeholder under the
        // power. Build 677: the power is always there (0.0 W from the start
        // of a transmission), so the two lines never vanish.
        if (!sUnit.isEmpty())
            // Build 714 (operator, 25.11): the number alone, no ":1"; the
            // placeholder in the same form.
            // Build 716 (operator: "an SWR over 9.9 reads 9.9").
            level = (std::isfinite(m_txValSwr) && m_txValSwr >= 1.0)
                ? QStringLiteral("SWR ") + QString::number(std::min(m_txValSwr, 9.9), 'f', 1)
                : QStringLiteral("SWR _._");
    } else if (m_smartMtrWidget && m_smartMtr && m_smartMtrWidget->showsSignalValues()
        && std::isfinite(m_smartValDbm)) {
        m_smartMtrWidget->valueStrings(m_smartValDbm, sUnit, level);
        if (sUnit.isEmpty()) {   // a level without an S unit: one line
            sUnit = level;
            level.clear();
        }
        // Build 556: a capital S ("S6"; "+10dB" and a dBFS-only reading are
        // left as they are).
        if (sUnit.startsWith(QLatin1Char('s')))
            sUnit[0] = QLatin1Char('S');
    }
    auto joined = [&](QChar sep) {
        return level.isEmpty() ? sUnit : sUnit + sep + level;
    };

    QString text;
    bool room = true;
#ifdef HAVE_RADE
    // FreeDV writes its SNR and offset in the same place.
    room = !(m_radeStatusLabel && !m_radeStatusLabel->isHidden());
#endif
    if (room && !m_collapsed)
        text = joined(QLatin1Char('\n'));
    if (m_smartMtrValueLabel->text() != text) {
        m_smartMtrValueLabel->setText(text);
        // Build 556: as wide as the widest line, within the gap left of the
        // frequency (known once the row has been laid out).
        // Build 714: plus the gap of two spaces to the frequency field, and
        // never wider than the row's room left of the frequency field.
        int w = 0;
        int pad = 0;
        if (!text.isEmpty()) {
            m_smartMtrValueLabel->ensurePolished();
            const QFontMetrics fm = m_smartMtrValueLabel->fontMetrics();
            const QStringList lines = text.split(QLatin1Char('\n'));
            for (const QString& line : lines)
                w = qMax(w, fm.horizontalAdvance(line));
            // Build 716 took one space away from 714's two; the operator had
            // meant one MORE (build 718, 25.11: "move them two spaces further
            // away" from 716's one): three spaces.
            pad = 3 * fm.horizontalAdvance(QLatin1Char(' '));
            w += 2 + pad;
            if (m_freqStack && m_freqRow && m_freqRow->geometry().isValid()) {
                int left = m_freqRow->geometry().left();
#ifdef HAVE_RADE
                if (m_radeStatusLabel && !m_radeStatusLabel->isHidden())
                    left = m_radeStatusLabel->geometry().right() + 1;
#endif
                const int room = m_freqStack->x() - left;
                if (room > 0)
                    w = qMin(w, room);
            }
        }
        if (auto* centred = dynamic_cast<CenteredLinesLabel*>(m_smartMtrValueLabel))
            centred->setRightPad(pad);
        m_smartMtrValueLabel->setFixedWidth(qMax(0, w));
    }

    // Build 547: the collapsed flag has them under its frequency, in one line.
    if (!m_collapsedValueLabel)
        return;
    const QString line = (m_collapsed && m_collapsedFreqLabel
                          && !m_collapsedFreqLabel->isHidden())
        ? joined(QLatin1Char(' ')) : QString();
    static_cast<OutlinedValueLabel*>(m_collapsedValueLabel.data())->setValueOpacity(opacity);
    const bool shown = !m_collapsedValueLabel->isHidden();
    if (m_collapsedValueLabel->text() == line && shown == !line.isEmpty())
        return;
    m_collapsedValueLabel->setText(line);
    m_collapsedValueLabel->adjustSize();
    m_collapsedValueLabel->setVisible(!line.isEmpty());
    placeCollapsedLabels();
}

void VfoWidget::onSmartMtrRepainted()
{
    // Build 545: the numbers are a label in the flag now; the spectrum draws
    // nothing for them and needs no redraw. Build 562: nor are they the
    // needle's -- see smartMtrValueTick().
}

// Build 562 (operator, 21.11: "a peak detector of 0.5 s on those numbers, so
// they update every 0.5 s"). Build 563 (operator: "they must not be separate
// -- the SmartMTR takes the same values as the main S-meter, so the detector
// setting acts on both"): every 0.5 s, the highest value the S-meter stream
// of this flag brought in that time -- the very values the needle and the
// S-Meter view get, on the detector chosen in Setup > Receive. Build 562's
// separate RMS reading is gone.
void VfoWidget::smartMtrValueTick()
{
    m_smartValDbm = m_smartValWindowMax;
    m_smartValWindowMax = std::numeric_limits<double>::quiet_NaN();
    // Build 675: the TX numbers on the same clock -- the highest forward power
    // and the highest SWR of the last 0.5 s.
    // Build 677 (operator, 24.11: "the text must never vanish, that would be
    // blinking -- it must always show something"): a 0.5 s with no TX meter
    // reading at all keeps the numbers shown; one with readings but no valid
    // SWR shows the SWR placeholder.
    if (m_txWindowHadReading) {
        if (std::isfinite(m_txWindowPowerMax))
            m_txValPowerW = m_txWindowPowerMax;
        m_txValSwr = m_txWindowSwrMax;
    }
    m_txWindowHadReading = false;
    m_txWindowPowerMax = std::numeric_limits<double>::quiet_NaN();
    m_txWindowSwrMax = std::numeric_limits<double>::quiet_NaN();
    updateSmartMtrValueText();
}

// Build 675: the TX numbers take the place of the receive numbers when the
// receive numbers would be shown there (SmartMTR view with values on) and
// this flag is the transmitting TX slice -- the flag whose SmartMTR shows the
// TX meter.
bool VfoWidget::txValuesShown() const
{
    return m_transmitting && m_slice && m_slice->isTxSlice()
        && m_smartMtrWidget && m_smartMtr
        && MeterViewController::instance().showValues() != DisplaySettings::MeterValues::None;
}

void VfoWidget::drawSmartMtrLabels(QPainter& p) const
{
    // Build 545: nothing is drawn below the flag any more (see
    // updateSmartMtrValueText()).
    Q_UNUSED(p);
}

void VfoWidget::setMicLevel(float micDbfs, float micPeakDbfs)
{
    m_micDbfs = micDbfs;
    m_micPeakDbfs = micPeakDbfs;
    if (m_transmitting && m_slice && m_slice->isTxSlice())
        pushSmartMtrInput();
}

void VfoWidget::setTxSwr(float swr)
{
    m_swr = swr;
    // Build 675: the 0.5 s peak for the flag's numbers (1.0 at least: an
    // absent SWR comes as 0).
    if (m_transmitting && m_slice && m_slice->isTxSlice() && swr >= 1.0f
        && !(swr <= m_txWindowSwrMax))
        m_txWindowSwrMax = swr;
    if (m_transmitting && m_slice && m_slice->isTxSlice())
        pushSmartMtrInput();
}

void VfoWidget::setTxPower(float fwdPowerW)
{
    m_fwdPowerW = fwdPowerW;
    if (m_transmitting && m_slice && m_slice->isTxSlice()) {
        m_txWindowHadReading = true;   // build 677
        if (std::isfinite(fwdPowerW) && !(fwdPowerW <= m_txWindowPowerMax))
            m_txWindowPowerMax = fwdPowerW;   // build 675
    }
    if (m_transmitting && m_slice && m_slice->isTxSlice())
        pushSmartMtrInput();
}

void VfoWidget::setTxAlc(float alcDbfs)
{
    // Build 1009: the multi meter's ALC reading (MeterModel::swAlcChanged).
    if (!std::isfinite(alcDbfs))
        return;
    m_alcDbfs = alcDbfs;
    if (m_transmitting && m_slice && m_slice->isTxSlice())
        pushSmartMtrInput();
}

void VfoWidget::setTxAlcGain(float gainDb)
{
    // Build 1009: NaN = no reading (receive, or no ALC gain meter).
    m_alcGainDb = gainDb;
    if (m_transmitting && m_slice && m_slice->isTxSlice())
        pushSmartMtrInput();
}

void VfoWidget::setTxCompression(float compPeakDb)
{
    m_compPeakDb = compPeakDb;
    if (m_transmitting && m_slice && m_slice->isTxSlice())
        pushSmartMtrInput();
}

double VfoWidget::txPowerFullScaleW() const
{
    // Exciter forward-power scale, mirroring TxApplet::setPowerScale (which shows
    // exciter power and ignores the amplifier — amp output lives in the AMP
    // applet). Rated power comes from the same source the radio gauges use, with
    // the Aurora model-name bump MainWindow_Wiring applies; the scale top then
    // sits kPowerHeadroom above rated (red zone begins at rated, in buildPowerConfig).
    // ANAN fork build 712 (operator, 25.11: "the SmartMTR on the flag too"):
    // Max Level of Power Meter Calibration is the top; SmartMtrConfig puts
    // the red zone at top / kPowerHeadroom (Max Level / 1.2), as on the others.
    if (m_radioModel) {
        if (const int maxLevel = ananPowerMaxLevel(*m_radioModel); maxLevel > 0)
            return static_cast<double>(maxLevel);
    }
    int ratedW = m_txModel ? m_txModel->maxPowerLevel() : 100;
    if (ratedW <= 100 && m_radioModel
        && m_radioModel->model().startsWith(QStringLiteral("AU-")))
        ratedW = 500;
    // ANAN fork build 578 (operator, 21.11): the Odyssey-3 is rated 50 W --
    // scale to 60 W, red from 50 W.
    if (ratedW <= 100 && m_radioModel) {
        if (const int rated = ananRatedWatts(*m_radioModel); rated > 0)
            ratedW = rated;
    }
    return ratedW * kPowerHeadroom;
}

void VfoWidget::setTransmitting(bool tx)
{
    if (m_transmitting == tx)
        return;
    m_transmitting = tx;
    // Build 1009: each transmission (and receive) starts without an ALC gain
    // line and with the ALC peak at the scale's floor, as the multi meter.
    m_alcGainDb = std::numeric_limits<float>::quiet_NaN();
    m_alcDbfs = -20.0f;
    pushSmartMtrInput(); // switch the SmartMTR kind (signal <-> mic)
    // Build 675: each transmission starts its TX numbers afresh. Build 677
    // (operator: "the text must never vanish"): it starts at once with
    // "0.0 W" over "SWR __:_" instead of an empty place until the first
    // 0.5 s tick, and back on receive the last receive numbers stay until
    // their own next tick.
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    m_txValPowerW = 0.0;
    m_txValSwr = m_txWindowPowerMax = m_txWindowSwrMax = nan;
    m_txWindowHadReading = false;
    updateSmartMtrValueText();
}

void VfoWidget::setReceiveMeterReading(
    const KiwiSdrProtocol::MeterReading& reading)
{
    if (m_relativeSignal) { m_dbmLabel->setAccessibleDescription({}); }
    m_relativeSignal = false;
    m_receiveMeterReading = reading;
    m_receiveMeterReadingActive = true;
    const bool hasDisplayDbm =
        (reading.capability == KiwiSdrProtocol::MeterCapability::CalibratedSndMeter
         || reading.capability == KiwiSdrProtocol::MeterCapability::Experimental)
        && reading.hasDbm;

    m_signalHasDbm = hasDisplayDbm;
    if (hasDisplayDbm) {
        m_signalDbm = reading.dbm;
        m_dbmLabel->setText(QString("%1 dBm").arg(static_cast<int>(reading.dbm)));
        m_dbmLabel->setAccessibleName("Signal level dBm");
    } else {
        m_signalDbm = -130.0f;
        m_dbmLabel->setText(QStringLiteral("Meter ---"));
        m_dbmLabel->setAccessibleName("Meter unavailable");
    }
    updateSignalMeterTarget();
    pushSmartMtrInput();
    if (QAccessible::isActive()) {
        QAccessibleValueChangeEvent event(this, m_dbmLabel->text());
        QAccessible::updateAccessibility(&event);
    }
}

float VfoWidget::signalDbmToMeterFraction(float dbm)
{
    constexpr float kS0Dbm = -127.0f;
    constexpr float kS9Dbm = -73.0f;
    constexpr float kS9Plus60Dbm = -13.0f;

    if (dbm <= kS0Dbm) {
        return 0.0f;
    }
    if (dbm <= kS9Dbm) {
        return (dbm - kS0Dbm) / (kS9Dbm - kS0Dbm) * 0.6f;
    }
    if (dbm <= kS9Plus60Dbm) {
        return 0.6f + (dbm - kS9Dbm) / (kS9Plus60Dbm - kS9Dbm) * 0.4f;
    }
    return 1.0f;
}

void VfoWidget::updateSignalMeterTarget()
{
    if (m_relativeSignal) {
        m_targetSignalMeterFraction = m_relativeSignalValid
            ? std::clamp((m_signalDbm + 120.0f) / 120.0f, 0.0f, 1.0f) : 0.0f;
    } else if (usesUnavailableSignalMeter()) {
        m_targetSignalMeterFraction = 0.0f;
    } else {
        m_targetSignalMeterFraction = signalDbmToMeterFraction(m_signalDbm);
    }

    // Only the selected meter needs animation. Keep the standard bar seeded
    // for switching back, without repainting the whole flag behind SmartMTR.
    if (m_smartMtr || (m_relativeSignal && !m_relativeSignalValid)) {
        m_signalMeterAnimation.stop();
        m_signalMeterFraction = m_targetSignalMeterFraction;
        if (!m_smartMtr) { update(); }
        return;
    }

    if (qAbs(m_targetSignalMeterFraction - m_signalMeterFraction) <= kSignalMeterSnapEpsilon) {
        m_signalMeterFraction = m_targetSignalMeterFraction;
        if (m_signalMeterAnimation.isActive()) {
            m_signalMeterAnimation.stop();
        }
        update();
        return;
    }

    if (!m_signalMeterAnimation.isActive()) {
        m_signalMeterElapsed.restart();
        m_signalMeterAnimation.start();
    }
}

bool VfoWidget::usesUnavailableSignalMeter() const
{
    return m_receiveMeterReadingActive
        && !(m_receiveMeterReading.valid
            && (m_receiveMeterReading.capability
                    == KiwiSdrProtocol::MeterCapability::CalibratedSndMeter
                || m_receiveMeterReading.capability
                    == KiwiSdrProtocol::MeterCapability::Experimental)
            && m_receiveMeterReading.hasDbm);
}

void VfoWidget::animateSignalMeter()
{
    const qint64 elapsedMs = m_signalMeterElapsed.restart();
    if (elapsedMs <= 0) {
        return;
    }

    const float delta = m_targetSignalMeterFraction - m_signalMeterFraction;
    const float elapsedSeconds = static_cast<float>(elapsedMs) / 1000.0f;
    const float timeConstant = (delta >= 0.0f) ? kSignalMeterAttackTimeSeconds
                                               : kSignalMeterReleaseTimeSeconds;
    const float alpha = 1.0f - std::exp(-elapsedSeconds / timeConstant);

    if (qAbs(delta) <= kSignalMeterSnapEpsilon) {
        m_signalMeterFraction = m_targetSignalMeterFraction;
        m_signalMeterAnimation.stop();
    } else {
        m_signalMeterFraction += delta * alpha;
    }

    update();
}

// ── Slice connection ──────────────────────────────────────────────────────────

void VfoWidget::setSlice(SliceModel* slice)
{
    qDebug() << "VfoWidget::setSlice:" << (slice ? slice->sliceId() : -1)
             << "old:" << (m_slice ? m_slice->sliceId() : -1);
    if (m_slice)
        m_slice->disconnect(this);
    m_slice = slice;
    syncAutoAgcThreshold();
    m_dspResetSlice = slice;
    m_dspResetIntentArmed = false;
    updateDspParameterResetControls();
    setProperty("sliceId", m_slice ? m_slice->sliceId() : -1);
    if (!m_slice) {
        updateFreqLabel();
        updateCaptureStatus();
        return;
    }

    const auto refreshConfirmed = [this] {
        if (m_slice && m_slice->receiveControlsConfirmed()) { syncFromSlice(); }
    };
    // Restore accepted presentation after the originating widget finishes its
    // click handler; pending requests never masquerade as DSP readback.
    connect(m_slice, &SliceModel::receiveAgcRequested, this, refreshConfirmed, Qt::QueuedConnection);
    connect(m_slice, &SliceModel::receiveDspRequested, this, refreshConfirmed, Qt::QueuedConnection);
    connect(m_slice, &SliceModel::ritCommandIssued, this, refreshConfirmed, Qt::QueuedConnection);

    // Load per-slice display prefs now that we know the slice ID, then push
    // them out so the SpectrumWidget's overlay picks up the saved style. This
    // runs after wireVfoWidget() has connected markerStyleChanged (#1526).
    loadDisplayPrefs();
    connect(m_slice, &SliceModel::agcThresholdModeChanged,
            this, &VfoWidget::syncAutoAgcThreshold);
    connect(m_slice, &SliceModel::externalReceiveReplacementChanged,
            this, &VfoWidget::syncAutoAgcThreshold);
    emit markerStyleChanged(m_markerWidth, m_filterEdgesHidden);
    // Restore the per-slice adaptive RX filter config (RFC #3878) — bounds and
    // presets only; the enabled state is session-scoped and always starts off
    // (the operator opts in each session). Single load site (the flag is always
    // present per slice); the RX-applet copy just reflects the loaded slice.
    AdaptiveFilterControls::loadPrefs(m_slice);

    connect(m_slice, &SliceModel::externalReceiveReplacementChanged,
            this, &VfoWidget::updateDspParameterResetControls);
    connect(m_slice, &SliceModel::receiveObservationChanged,
            this, &VfoWidget::updateDspParameterResetControls);

    // Frequency
    connect(m_slice, &SliceModel::frequencyChanged, this, [this](double) {
        updateFreqLabel();
        updateQuickModeButtons();   // build 330: an SSB button's label follows the band
    });
    connect(m_slice, &SliceModel::inCaptureChanged, this, [this](bool) {
        updateCaptureStatus();
    });
    // Blocked tune: cancel any in-flight direct-entry (widget-local side
    // effect), then let lockedFeedbackActiveChanged drive the LOCKED repaint.
    connect(m_slice, &SliceModel::tuneBlockedByLock, this, [this] {
        if (m_freqStack && m_freqStack->currentIndex() == 1)
            cancelDirectEntry();
    });
    connect(m_slice, &SliceModel::lockedFeedbackActiveChanged,
            this, [this](bool) { updateFreqLabel(); });

    // Per-client letter — refresh the slice badge when index_letter arrives
    // or changes (Multi-Flex sessions, see #2606).
    connect(m_slice, &SliceModel::letterChanged, this, [this](const QString&) {
        syncFromSlice();
        update();   // collapsed-mode badge is painted in paintEvent
    });

    // Slice-level → shared DSP slider: when the active target's level
    // changes externally (radio echo, profile load, MIDI), update the
    // slider in-place without firing back into the slice.
    auto wireLevelEcho = [this](auto signal, DspLevelTarget tag) {
        connect(m_slice, signal, this, [this, tag](int v) {
            if (m_dspLevelTarget != tag || !m_dspLevelSlider) return;
            QSignalBlocker b(m_dspLevelSlider);
            m_dspLevelSlider->setValue(v);
            m_dspLevelValue->setText(QString::number(v));
        });
    };
    wireLevelEcho(&SliceModel::nrLevelChanged,   LvlNR);
    wireLevelEcho(&SliceModel::nbLevelChanged,   LvlNB);
    wireLevelEcho(&SliceModel::anfLevelChanged,  LvlAnf);
    wireLevelEcho(&SliceModel::nrlLevelChanged,  LvlNrl);
    wireLevelEcho(&SliceModel::nrsLevelChanged,  LvlNrs);
    connect(m_slice, &SliceModel::nrsLevelMaximumChanged, this, [this](int) {
        if (m_dspLevelTarget == LvlNrs) {
            setDspLevelTarget(LvlNrs);
        }
    });
    wireLevelEcho(&SliceModel::nrfLevelChanged,  LvlNrf);
    wireLevelEcho(&SliceModel::anflLevelChanged, LvlAnfl);
    wireLevelEcho(&SliceModel::mnLevelChanged,   LvlMn);
    // Mode list (dynamic from radio)
    connect(m_slice, &SliceModel::modeListChanged, this, [this](const QStringList& modes) {
        if (modes.isEmpty()) return;          // keep static fallback list (#891)
        QSignalBlocker sb(m_modeCombo);
        QString cur = m_modeCombo->currentText();
        m_modeCombo->clear();
        m_modeCombo->addItems(filterUnavailableDigitalVoiceModes(modes));
#ifdef HAVE_RADE
        if (m_modeCombo->findText("FDV") < 0)
            m_modeCombo->addItem("FDV");
#endif
        int idx = m_modeCombo->findText(cur);
        if (idx >= 0) m_modeCombo->setCurrentIndex(idx);
    });
    // Populate now if already available
    if (!m_slice->modeList().isEmpty()) {
        QSignalBlocker sb(m_modeCombo);
        QString cur = m_modeCombo->currentText();
        m_modeCombo->clear();
        m_modeCombo->addItems(filterUnavailableDigitalVoiceModes(m_slice->modeList()));
#ifdef HAVE_RADE
        if (m_modeCombo->findText("FDV") < 0)
            m_modeCombo->addItem("FDV");
#endif
        int idx = m_modeCombo->findText(cur);
        if (idx >= 0) m_modeCombo->setCurrentIndex(idx);
    }
    connect(m_slice, &SliceModel::activeChanged, this, [this](bool) {
        syncSqlVisuals();
    });
    connect(m_slice, &SliceModel::externalReceiveAutoSquelchChanged,
            this, [this](bool) {
        syncSqlVisuals();
    });
    // Mode
    connect(m_slice, &SliceModel::modeChanged, this, [this](const QString& mode) {
        updateAgcSliderFromSlice();
        updateDspParameterResetControls();
        m_tabBtns[2]->setText(fdvShown() ? QStringLiteral("FDV") : mode);  // update mode tab label
        updateModeTab();
        // Show/hide mode-specific DSP controls
        // Categorize by mode family (supports future/unknown modes)
        bool isRtty = (mode == "RTTY");
        bool isCw   = isCwMode(mode);
        bool isDig  = (mode == "DIGL" || mode == "DIGU" || mode == "NT");
        bool isFm   = isFmRfMode(mode);
        bool hasToneControls = hasFmToneControls(mode);
        bool isFdv  = mode.startsWith("FDV");  // FDVU, FDVM, etc.
        // Swap DSP tab label to OPT for FM modes
        m_tabBtns[1]->setText(isFm ? "OPT" : "DSP");
        m_rttyContainer->setVisible(isRtty);
        m_apfContainer->setVisible(isCw);
        m_digContainer->setVisible(isDig && !isFdv && mode != "NT");
        m_fmContainer->setVisible(isFm);
        m_fmToneContainer->setVisible(hasToneControls);
        configureFmToneControls();
        if (isDig) {
            int off = (mode == "DIGL") ? m_slice->diglOffset() : m_slice->diguOffset();
            m_digOffsetLabel->setText(QString::number(off));
        }
        // CW: show APF, hide ANF/RNN/ANFL/ANFT
        // RTTY/DIG/FDV: hide ANF/ANFL/ANFT
        bool isVoice = !isRtty && !isCw && !isDig && !isFm && !isFdv;
        // Disable squelch in digital, RTTY, and CW modes
        // Digital/RTTY: audio feeds external decoders via DAX, SQL not meaningful
        //   and gates weak FSK signals (#2504)
        // CW: radio locks squelch on at fixed level, rejects changes
        const RadioCapabilities sqlCaps = m_radioModel ? m_radioModel->backendCapabilities()
                                                   : RadioCapabilities{};
        const bool sqlDisabled = !ModeFilters::squelchAvailableInMode(mode,
            m_radioModel && m_radioModel->isConnected()
                ? (sqlCaps.squelchLevelScale ? &*sqlCaps.squelchLevelScale : nullptr)
                : (m_exclusiveSquelch ? &*m_exclusiveSquelch : nullptr),
            m_radioModel && m_radioModel->isConnected()
                && m_radioModel->backendCapabilities().hasModeIndependentSquelch,
            m_slice && m_slice->externalReceiveReplacementActive());
        m_sqlBtn->setEnabled(!sqlDisabled);
        m_sqlSlider->setEnabled(!sqlDisabled);
        if (m_filterAvailability) { m_filterAvailability->refreshEngaged(); }
        if (sqlDisabled && m_slice) {
            m_slice->setSquelchEchoIsManual(false);
            // CW keeps native SQL untouched while Auto's manual provenance
            // survives the unavailable visit on the slice, independent of focus.
            if (m_slice->displayAutoSquelch()) {
                m_slice->setRestoreManualSquelchAfterMode(true);
            }
            if ((m_slice->receiveSquelchOn() || m_slice->displayAutoSquelch())
                && (isDig || isRtty || mode == "DFM")) {
                m_slice->setRestoreManualSquelchAfterMode(true);
                m_slice->setSquelch(false, m_slice->receiveSquelchLevel());
                QSignalBlocker sb(m_sqlBtn);
                m_sqlBtn->setChecked(false);
            }
        } else if (!sqlDisabled && m_slice && !m_slice->externalReceiveReplacementActive()
            && m_slice->restoreManualSquelchAfterMode()) {
            m_slice->restoreManualSquelchAfterModeChange();
            QSignalBlocker sb(m_sqlBtn);
            m_sqlBtn->setChecked(true);
        }
        syncSqlVisuals();
        m_apfBtn->setVisible(isCw);
        // Mode eligibility only — applyRadioSideDspVisibility() ANDs the radio's
        // hasRadioSideDsp capability in. The rule here is unchanged, INCLUDING
        // isVoice's !isFdv term, which syncFromSlice() does not carry.
        m_anfModeOk  = isVoice;
        m_anflModeOk = isVoice;
        m_anftModeOk = isVoice;
        // NOT gated on voice, unlike the auto notches above. A manual notch is
        // placed by the operator at a tone they can see, and the tone that most
        // needs notching in CW or a digital mode is an interfering carrier
        // inside a narrow filter — exactly where an automatic notch is least
        // useful and this one is most. FM is the only exclusion, and only
        // because the radio itself runs no receive DSP there.
        m_mnModeOk = !isFm;
        // Hide all DSP buttons in FM mode
        m_nrModeOk = !isFm;
        m_nbModeOk = !isFm;
        // NRL is available on 6000-series too (#2177)
        m_nrlModeOk = !isFm;
        applyRadioSideDspVisibility();
        refreshNbControls();
        // 8000-series-only firmware DSP filters — shared rule (#2177)
        updateExtendedDspVisibility();
        updateDspTabAccent();
        relayoutDspGrid();
        updateFilterLabel();
        if (m_tabStack->isVisible()) relayoutToCurrentContent();
    });
    // Filter
    connect(m_slice, &SliceModel::filterChanged, this, [this](int, int) {
        updateFilterLabel();
        updateFilterHighlight();
    });
    // Adaptive RX filter (RFC #3878): the filter-width label shows "AUTO" while a
    // live fit is applied. The control group (checkbox + bounds) self-syncs from
    // the slice inside AdaptiveFilterControls, so we only refresh the label here.
    connect(m_slice, &SliceModel::adaptiveActiveChanged, this, [this](bool) {
        updateFilterLabel();
    });
    connect(m_slice, &SliceModel::adaptiveFilterEnabledChanged, this, [this](bool) {
        updateFilterLabel();
    });
    // Antennas
    connect(m_slice, &SliceModel::rxAntennaChanged, this, [this](const QString& ant) {
        m_updatingFromModel = true; updateAntennaButton(m_rxAntBtn, ant, false); m_updatingFromModel = false;
    });
    connect(m_slice, &SliceModel::txAntennaChanged, this, [this](const QString& ant) {
        m_updatingFromModel = true; updateAntennaButton(m_txAntBtn, ant, true); m_updatingFromModel = false;
    });
    connect(m_slice, &SliceModel::rxAntennaListChanged,
            this, [this](const QStringList&) { updateAntennaButtons(); });
    connect(m_slice, &SliceModel::txAntennaListChanged,
            this, [this](const QStringList&) { updateAntennaButtons(); });
    // TX slice — toggle between red (active TX) and grey (clickable to set TX)
    connect(m_slice, &SliceModel::txSliceChanged, this, [this](bool tx) {
        updateTxBadgeStyle(tx);
    });
    // Audio
    connect(m_slice, &SliceModel::audioGainChanged, this, [this](float g) {
        m_updatingFromModel = true;
        m_afGainSlider->setValue(static_cast<int>(g));
        m_updatingFromModel = false;
    });
    connect(m_slice, &SliceModel::audioMuteChanged, this, [this](bool mute) {
        m_updatingFromModel = true;
        m_muteBtn->setChecked(mute);
        m_updatingFromModel = false;
    });
    connect(m_slice, &SliceModel::audioPanChanged, this, [this](int pan) {
        m_updatingFromModel = true;
        m_panSlider->setValue(pan);
        m_updatingFromModel = false;
    });
    // Diversity sync
    {
        QSignalBlocker sb(m_divBtn);
        m_divBtn->setChecked(m_slice->diversity());
    }
    connect(m_slice, &SliceModel::diversityChanged, this, [this](bool on) {
        QSignalBlocker sb(m_divBtn);
        m_divBtn->setChecked(on);
        syncEscPanelVisibility();
    });
    // ESC sync — phase is in radians, display as degrees
    {
        QSignalBlocker sb(m_escBtn);
        m_escBtn->setChecked(m_slice->escEnabled());
    }
    {
        float gain = m_slice->escGain();
        QSignalBlocker sb(m_escGainSlider);
        m_escGainSlider->setValue(static_cast<int>(gain * 100.0f));
        m_escGainLbl->setText(QString::number(gain, 'f', 2));
        m_phaseKnob->setGain(gain);
    }
    {
        float rad = m_slice->escPhaseShift();
        int deg = static_cast<int>(rad * 180.0f / M_PI) % 360;
        QSignalBlocker sb(m_escPhaseSlider);
        m_escPhaseSlider->setValue(deg / 5);
        m_escPhaseLbl->setText(QString::number(deg) + QChar(0x00B0));
        m_phaseKnob->setPhase(rad);
    }
    syncEscPanelVisibility();
    connect(m_slice, &SliceModel::escEnabledChanged, this, [this](bool on) {
        m_updatingFromModel = true;
        QSignalBlocker sb(m_escBtn);
        m_escBtn->setChecked(on);
        m_updatingFromModel = false;
    });
    connect(m_slice, &SliceModel::escGainChanged, this, [this](float gain) {
        m_updatingFromModel = true;
        QSignalBlocker sb(m_escGainSlider);
        m_escGainSlider->setValue(static_cast<int>(gain * 100.0f));
        m_escGainLbl->setText(QString::number(gain, 'f', 2));
        m_phaseKnob->setGain(gain);
        m_updatingFromModel = false;
    });
    connect(m_slice, &SliceModel::escPhaseShiftChanged, this, [this](float rad) {
        m_updatingFromModel = true;
        int deg = static_cast<int>(rad * 180.0f / M_PI) % 360;
        m_escPhaseSlider->setValue(deg / 5);
        m_escPhaseLbl->setText(QString::number(deg) + QChar(0x00B0));
        m_phaseKnob->setPhase(rad);
        m_updatingFromModel = false;
    });
    // DSP toggles
    auto connectDsp = [this](auto signal, QPushButton* btn) {
        connect(m_slice, signal, this, [this, btn](bool on) {
            m_updatingFromModel = true;
            QSignalBlocker sb(btn);
            btn->setChecked(on);
            m_updatingFromModel = false;
            updateDspTabAccent();
        });
    };
    // Leveled variant — also push/pop the shared DSP-level slider stack
    // when state changes arrive from the radio.  Without this the slider
    // is missing on launch for any DSP enabled in the radio's saved
    // profile until the user manually toggles it (#startup-slider).
    auto connectLeveledDsp = [this](auto signal, QPushButton* btn,
                                    DspLevelTarget tag) {
        connect(m_slice, signal, this, [this, btn, tag](bool on) {
            m_updatingFromModel = true;
            QSignalBlocker sb(btn);
            btn->setChecked(on);
            m_updatingFromModel = false;
            if (on) pushDspLevelTarget(tag);
            else    popDspLevelTarget(tag);
            updateDspTabAccent();
        });
    };
    connectLeveledDsp(&SliceModel::nbChanged,   m_nbBtn,   LvlNB);
    // The kind on top of the bool: same button, but its label says which blanker
    // and the fill row appears with NB2.
    connect(m_slice, &SliceModel::nbKindChanged, this,
            [this](AetherSDR::NoiseBlankerKind) { refreshNbControls(); });
    connect(m_slice, &SliceModel::nbFillChanged, this,
            [this](AetherSDR::NoiseBlankerFill) { refreshNbControls(); });
    connectLeveledDsp(&SliceModel::nrChanged,   m_nrBtn,   LvlNR);
    connectLeveledDsp(&SliceModel::anfChanged,  m_anfBtn,  LvlAnf);
    connectLeveledDsp(&SliceModel::nrlChanged,  m_nrlBtn,  LvlNrl);
    connectLeveledDsp(&SliceModel::nrsChanged,  m_nrsBtn,  LvlNrs);
    connectDsp(&SliceModel::rnnChanged, m_rnnBtn);     // toggle-only, no level
    connectLeveledDsp(&SliceModel::nrfChanged,  m_nrfBtn,  LvlNrf);
    connectLeveledDsp(&SliceModel::anflChanged, m_anflBtn, LvlAnfl);
    connectDsp(&SliceModel::anftChanged, m_anftBtn);   // toggle-only, no level
    connectLeveledDsp(&SliceModel::mnChanged,   m_mnBtn,   LvlMn);
    connectDsp(&SliceModel::apfChanged, m_apfBtn);     // own level row
    // The level row follows the filter's engagement, radio-echo included —
    // a slider that talks to a disengaged filter reads as "APF is broken" (#4658).
    connect(m_slice, &SliceModel::apfChanged, this, [this](bool on) {
        m_apfContainer->setEnabled(on);
    });
    connect(m_slice, &SliceModel::apfLevelChanged, this, [this](int v) {
        m_updatingFromModel = true;
        m_apfSlider->setValue(v);
        m_apfValueLbl->setText(QString::number(v));
        m_updatingFromModel = false;
    });
    // Squelch.  When mirrored against an RxApplet, the slider represents
    // the operator-chosen dB margin in Auto mode (NOT the algorithm-
    // suggested level), so skip the value update when m_sqlMode is Auto.
    // The 3-way button visuals are driven separately via syncSqlVisuals
    // on sqlModeChanged — we don't need to touch the button here.
    auto updateSquelchUi = [this](bool on, int level) {
        m_updatingFromModel = true;
        if (mirrorsRxAppletSql()) {
            const bool inAuto =
                (m_rxApplet->sqlMode() == RxApplet::SqlMode::Auto);
            if (!inAuto)
                m_sqlSlider->setValue(level);
        } else {
            if (m_sqlBtn->isEnabled())
                m_sqlBtn->setChecked(on);
            if (!(m_slice && m_slice->externalReceiveReplacementActive()
                  && standaloneSqlMode() == LocalSqlMode::Auto)) {
                m_sqlSlider->setValue(level);
            }
        }
        m_updatingFromModel = false;
        syncSqlVisuals();
    };
    connect(m_slice, &SliceModel::squelchChanged, this, [this, updateSquelchUi](bool on, int level) {
        if (m_slice && m_slice->externalReceiveReplacementActive()) {
            return;
        }
        updateSquelchUi(on, level);
    });
    connect(m_slice, &SliceModel::externalReceiveSquelchChanged,
            this, [this, updateSquelchUi](bool on, int level) {
        if (!m_slice || !m_slice->externalReceiveReplacementActive()) {
            return;
        }
        updateSquelchUi(on, level);
    });
    // AGC
    auto updateAgcModeUi = [this](const QString& mode) {
        Q_UNUSED(mode);
        m_updatingFromModel = true;
        QSignalBlocker sb(m_agcCmb);
        // Map protocol value to display text
        const QString receiveMode =
            m_slice ? m_slice->receiveAgcMode() : QString();
        if (receiveMode == "off") m_agcCmb->setCurrentText("Off");
        else if (receiveMode == "slow") m_agcCmb->setCurrentText("Slow");
        else if (receiveMode == "med") m_agcCmb->setCurrentText("Med");
        else if (receiveMode == "fast") m_agcCmb->setCurrentText("Fast");
        updateAgcSliderFromSlice();
        m_updatingFromModel = false;
    };
    connect(m_slice, &SliceModel::agcModeChanged, this, updateAgcModeUi);
    connect(m_slice, &SliceModel::externalReceiveAgcModeChanged,
            this, updateAgcModeUi);
    connect(m_slice, &SliceModel::agcThresholdChanged, this, [this](int v) {
        Q_UNUSED(v);
        m_updatingFromModel = true;
        if (m_slice && m_slice->receiveAgcMode() != "off") updateAgcSliderFromSlice();
        m_updatingFromModel = false;
    });
    connect(m_slice, &SliceModel::externalReceiveAgcThresholdChanged,
            this, [this](int v) {
        Q_UNUSED(v);
        m_updatingFromModel = true;
        if (m_slice && m_slice->receiveAgcMode() != "off") updateAgcSliderFromSlice();
        m_updatingFromModel = false;
    });
    connect(m_slice, &SliceModel::agcOffLevelChanged, this, [this](int v) {
        Q_UNUSED(v);
        m_updatingFromModel = true;
        if (m_slice && m_slice->receiveAgcMode() == "off") updateAgcSliderFromSlice();
        m_updatingFromModel = false;
    });
    connect(m_slice, &SliceModel::externalReceiveAgcOffLevelChanged,
            this, [this](int v) {
        Q_UNUSED(v);
        m_updatingFromModel = true;
        if (m_slice && m_slice->receiveAgcMode() == "off") updateAgcSliderFromSlice();
        m_updatingFromModel = false;
    });
    // RIT/XIT
    connect(m_slice, &SliceModel::ritChanged, this, [this](bool on, int hz) {
        m_updatingFromModel = true;
        QSignalBlocker sb(m_ritBtn);
        m_ritBtn->setChecked(on);
        m_ritLabel->setText(QString("%1%2 Hz").arg(hz >= 0 ? "+" : "").arg(hz));
        m_updatingFromModel = false;
        updateDspTabAccent();   // build 786: the X/RIT tab's accent
    });
    connect(m_slice, &SliceModel::xitChanged, this, [this](bool on, int hz) {
        m_updatingFromModel = true;
        QSignalBlocker sb(m_xitBtn);
        m_xitBtn->setChecked(on);
        m_xitLabel->setText(QString("%1%2 Hz").arg(hz >= 0 ? "+" : "").arg(hz));
        m_updatingFromModel = false;
        updateDspTabAccent();   // build 786: the X/RIT tab's accent
    });
    // FM controls
    connect(m_slice, &SliceModel::fmToneModeChanged, this, [this](const QString& mode) {
        m_updatingFromModel = true;
        QSignalBlocker sb(m_fmToneModeCmb);
        int idx = m_fmToneModeCmb->findData(mode);
        if (idx >= 0) m_fmToneModeCmb->setCurrentIndex(idx);
        configureFmToneControls();
        m_updatingFromModel = false;
    });
    connect(m_slice, &SliceModel::fmToneValueChanged, this, [this](const QString& val) {
        m_updatingFromModel = true;
        QSignalBlocker sb(m_fmToneValueCmb);
        int idx = m_fmToneValueCmb->findData(val);
        if (idx >= 0) m_fmToneValueCmb->setCurrentIndex(idx);
        m_updatingFromModel = false;
    });
    connect(m_slice, &SliceModel::fmToneRxValueChanged, this, [this](const QString& val) {
        if (!m_fmToneRxValueCmb) {
            return;
        }
        QSignalBlocker sb(m_fmToneRxValueCmb);
        const int idx = m_fmToneRxValueCmb->findData(val);
        if (idx >= 0) {
            m_fmToneRxValueCmb->setCurrentIndex(idx);
        }
    });
    connect(m_slice, &SliceModel::fmDtcsChanged, this,
            [this](int, bool, bool) { configureFmToneControls(); });
    connect(m_slice, &SliceModel::repeaterOffsetDirChanged, this, [this](const QString& dir) {
        m_updatingFromModel = true;
        QSignalBlocker b1(m_fmOffsetDown), b2(m_fmSimplexBtn), b3(m_fmOffsetUp);
        m_fmOffsetDown->setChecked(dir == "down");
        m_fmSimplexBtn->setChecked(dir == "simplex");
        m_fmOffsetUp->setChecked(dir == "up");
        m_updatingFromModel = false;
    });
    connect(m_slice, &SliceModel::fmRepeaterOffsetFreqChanged, this, [this](double mhz) {
        m_updatingFromModel = true;
        QSignalBlocker sb(m_fmOffsetSpin);
        m_fmOffsetSpin->setValue(mhz);
        m_updatingFromModel = false;
    });
    // DIG offset
    connect(m_slice, &SliceModel::diglOffsetChanged, this, [this](int hz) {
        if (m_slice && m_slice->mode() == "DIGL")
            m_digOffsetLabel->setText(QString::number(hz));
    });
    connect(m_slice, &SliceModel::diguOffsetChanged, this, [this](int hz) {
        if (m_slice && m_slice->mode() == "DIGU")
            m_digOffsetLabel->setText(QString::number(hz));
    });
    // RTTY Mark/Shift
    connect(m_slice, &SliceModel::rttyMarkChanged, this, [this](int hz) {
        m_markLabel->setText(QString::number(hz));
    });
    connect(m_slice, &SliceModel::rttyShiftChanged, this, [this](int hz) {
        m_shiftLabel->setText(QString::number(hz));
    });
    // DAX
    connect(m_slice, &SliceModel::daxChannelChanged, this, [this](int ch) {
        m_updatingFromModel = true;
        QSignalBlocker sb(m_daxCmb);
        m_daxCmb->setCurrentIndex(ch);
        m_updatingFromModel = false;
    });
    connect(m_slice, &SliceModel::lockedChanged, this, [this](bool locked) {
        QSignalBlocker b(m_lockVfoBtn);
        m_lockVfoBtn->setChecked(locked);
        m_lockVfoBtn->setText(locked ? "\xF0\x9F\x94\x92" : "\xF0\x9F\x94\x93");
        if (locked) {
            cancelDirectEntry();
        }
        // Unlock clears the LOCKED overlay centrally in SliceModel (#2983).
    });

    // Restore collapsed state from AppSettings
    {
        auto& s = AppSettings::instance();
        bool savedCollapsed = s.value(
            QString("SliceFlagCollapsed_%1").arg(m_slice->sliceId()), "False").toString() == "True";
        if (savedCollapsed != m_collapsed) {
            setCollapsed(savedCollapsed);
        }
    }

    syncFromSlice();
}

void VfoWidget::updateTxBadgeStyle(bool isTx)
{
    if (isTx) {
        AetherSDR::ButtonStyles::apply(m_txBadge, "vfo.badge.tx");
    } else {
        AetherSDR::ButtonStyles::apply(m_txBadge, "vfo.badge.rx");
    }
}

void VfoWidget::setSubSlice(SliceModel* sub)
{
    if (sub == m_subSlice)
        return;
    QObject::disconnect(m_subPanConn);
    QObject::disconnect(m_subGoneConn);
    m_subSlice = sub;
    const bool on = sub != nullptr;
    if (m_mainPanLbl)
        m_mainPanLbl->setVisible(on);
    if (m_subPanRow)
        m_subPanRow->setVisible(on);
    if (!on)
        return;
    m_updatingFromModel = true;
    m_subPanSlider->setValue(sub->audioPan());
    m_updatingFromModel = false;
    m_subPanConn = connect(sub, &SliceModel::audioPanChanged, this, [this](int pan) {
        m_updatingFromModel = true;
        m_subPanSlider->setValue(pan);
        m_updatingFromModel = false;
    });
    m_subGoneConn = connect(sub, &QObject::destroyed, this, [this] { setSubSlice(nullptr); });
}

void VfoWidget::updateSplitBadge(bool isTxSlice, bool isRxSplit)
{
    // Relabel unconditionally from the slice's current role: the click handler
    // dispatches on this text, so a stale "SWAP" after the split pair is torn
    // down (or after roles flip via swap) would keep emitting swapRequested()
    // and Split could never be re-enabled (#4051).
    m_splitBadge->setText(isTxSlice ? "SWAP" : "SPLIT");
    if (isTxSlice) {
        // TX slice in split pair — show SWAP button
        m_splitBadge->show();
        AetherSDR::ButtonStyles::apply(m_splitBadge, "vfo.split.swap");
    } else if (isRxSplit) {
        // RX slice that initiated split — red badge, full opacity
        m_splitBadge->show();
        AetherSDR::ButtonStyles::apply(m_splitBadge, "vfo.split.on");
    } else {
        // Split not active — ghosted on all slices
        m_splitBadge->show();
        AetherSDR::ButtonStyles::apply(m_splitBadge, "vfo.split.off");
    }
    if (m_splitVfo)
        m_splitBadge->hide();   // build 472: no SPLIT on the SPLIT VFO's flag
}

void VfoWidget::txBadgeClicked()
{
    if (!m_slice)
        return;
    // Build 475: in an ANAN split pair TX switches on every click.
    if (m_slice->isTxSlice() && m_txPartner) {
        m_txPartner->setTxSlice(true);
        return;
    }
    m_slice->setTxSlice(!m_slice->isTxSlice());
}

void VfoWidget::setTxPartner(SliceModel* partner)
{
    m_txPartner = partner;
}

void VfoWidget::setCloseToolTip(const QString& tip)
{
    if (m_closeSliceBtn && m_closeSliceBtn->toolTip() != tip)
        m_closeSliceBtn->setToolTip(tip);
}

void VfoWidget::setSplitTextLit(bool lit)
{
    // The label as without a split (text, brighter under the mouse): dim /
    // bright -- inactive / active, no colour (build 476). Build 511: lit
    // means "transmit is not on receiver A"; a click on the lit label puts
    // it back there, on the dim one does nothing (MainWindow).
    m_splitBadge->setText("SPLIT");
    AetherSDR::ButtonStyles::apply(m_splitBadge, lit ? "vfo.split.lit" : "vfo.split.off");
    // Build 494 (operator, 17.11: "on the collapsed flag of the main
    // receiver a press on TX shows a white PLI"): never shown on a
    // collapsed flag -- the label was put back there, clipped to its middle.
    if (m_splitVfo || m_collapsed)
        m_splitBadge->hide();
    else
        m_splitBadge->show();   // as updateSplitBadge() does
}

void VfoWidget::applySliceBadgeLook()
{
    if (!m_slice || !m_sliceBadge)
        return;
    // Slice badge — display follows SliceLetterDisplay AppSettings (#2606).
    const int id = m_slice->sliceId();
    if (m_vfoName.isEmpty())
        m_sliceBadge->setText(SliceLabel::richText(id, m_slice->letter()));
    else
        m_sliceBadge->setText(m_vfoName.toHtmlEscaped());   // build 472
    // Colour pairs with the visible letter: in Global mode that's the
    // global sliceId; in RadioIndexed mode it's the letter index so the
    // user's "A" slice is always the A colour regardless of slot.
    const int colourIdx = m_vfoNameColour >= 0
        ? m_vfoNameColour : SliceLabel::displayColorIndex(id, m_slice->letter());
    m_sliceBadge->setStyleSheet(
        QString("QLabel { background: %1; color: #000000; "
                "border-radius: 3px; font-weight: bold; font-size: 11px; }")
            .arg(SliceColorManager::instance().hexActive(colourIdx)));
}

void VfoWidget::setVfoName(const QString& name, int colourIdx)
{
    if (name == m_vfoName && colourIdx == m_vfoNameColour)
        return;
    m_vfoName = name;
    m_vfoNameColour = colourIdx;
    applySliceBadgeLook();
    update();
}

void VfoWidget::setSplitVfoMode(bool on)
{
    if (on == m_splitVfo || !m_hdrLayout || !m_splitSideBox)
        return;
    m_splitVfo = on;
    auto* side = m_splitSideBox->layout();
    if (on) {
        m_hdrLayout->removeWidget(m_txBadge);
        m_hdrLayout->removeWidget(m_sliceBadge);
        side->addWidget(m_txBadge);
        side->addWidget(m_sliceBadge);
        // Two rows in the 30 px of the frequency row.
        m_txBadge->setFixedSize(26, 14);
        m_sliceBadge->setFixedSize(26, 14);
        m_sliceBadge->setCursor(Qt::PointingHandCursor);
        m_sliceBadge->setToolTip(tr("SWAP: exchange frequencies with the main VFO"));
    } else {
        side->removeWidget(m_txBadge);
        side->removeWidget(m_sliceBadge);
        m_hdrLayout->addWidget(m_txBadge);
        m_hdrLayout->addWidget(m_sliceBadge);
        m_txBadge->setFixedSize(28, 20);
        m_sliceBadge->setFixedSize(20, 20);
        m_sliceBadge->setCursor(Qt::ArrowCursor);
        m_sliceBadge->setToolTip(QString());
    }
    if (!m_collapsed) {
        m_txBadge->show();
        m_sliceBadge->show();
        // Back to normal: the side buttons and rows come back; the tab stack,
        // meter menu and underline room stay closed (as after a collapse).
        if (!on) {
            QWidget* const rows[] = {m_rxAntBtn, m_txAntBtn, m_filterWidthLbl, m_splitBadge,
                                     m_meterStack, m_tabBar};
            for (QWidget* x : rows)
                if (x) x->show();
            QPushButton* const side[] = {m_closeSliceBtn.data(), m_lockVfoBtn.data(),
                                         m_recordBtn.data(), m_playBtn.data()};
            for (QPushButton* b : side)
                if (b) b->show();
            m_splitSideBox->hide();
            setMinimumWidth(WIDGET_W);
            setMaximumWidth(WIDGET_W);
        }
    }
    applySplitVfoLayout();
    relayoutToCurrentContent();
    if (parentWidget())
        parentWidget()->update();   // the spectrum re-places the flags
}

void VfoWidget::applySplitVfoLayout()
{
    if (!m_splitVfo || m_collapsed)
        return;
    // The S-meter stays (operator, 17.11): the SPLIT receiver's own level.
    // Its selector row does not open here (mousePressEvent).
    QWidget* const removed[] = {m_rxAntBtn, m_txAntBtn, m_filterWidthLbl, m_splitBadge,
                                m_meterUnderlineRoom, m_tabBar, m_meterMenuRow,
                                m_tabStack};
    if (m_meterStack)
        m_meterStack->show();
    for (QWidget* x : removed)
        if (x) x->hide();
    QPushButton* const sideBtns[] = {m_closeSliceBtn.data(), m_lockVfoBtn.data(),
                                     m_recordBtn.data(), m_playBtn.data()};
    for (QPushButton* b : sideBtns)
        if (b) b->hide();
    m_splitSideBox->show();
    m_txBadge->show();      // reparented into the side box: shown explicitly
    m_sliceBadge->show();
    // As narrow as its content: margins, the frequency, the TX / name column
    // (+ 4 px of slack for the row's leading stretch).
    const QMargins m = layout() ? layout()->contentsMargins() : QMargins(6, 2, 6, 4);
    const int w = m.left() + m.right() + m_freqStack->maximumWidth() + 4 + 26 + 4;
    if (minimumWidth() != w || maximumWidth() != w) {
        setMinimumWidth(w);
        setMaximumWidth(w);
    }
    relayoutToCurrentContent();
}

void VfoWidget::setRecordOn(bool on)
{
    if (m_recordBtn) {
        QSignalBlocker sb(m_recordBtn);
        m_recordBtn->setChecked(on);
    }
    if (on)
        m_recordPulse->start();
    else {
        m_recordPulse->stop();
        // Restore normal checked style
        if (m_recordBtn)
            AetherSDR::ButtonStyles::apply(m_recordBtn, "vfo.record.idle");
    }
}

void VfoWidget::setPlayOn(bool on)
{
    if (m_playBtn) {
        QSignalBlocker sb(m_playBtn);
        m_playBtn->setChecked(on);
    }
}

void VfoWidget::setPlayEnabled(bool enabled)
{
    if (m_playBtn)
        m_playBtn->setEnabled(enabled);
}

void VfoWidget::beginDirectEntry(QString source)
{
    if (m_slice && m_slice->isLocked()) {
        m_slice->notifyTuneBlockedByLock();
        return;
    }

    m_directEntrySource = source;
    if (m_slice) {
        m_freqEdit->setText(QString::number(m_slice->frequency(), 'f', 6));
        m_freqEdit->selectAll();
    }
    m_freqStack->setCurrentIndex(1);
    raise();
    m_freqEdit->setFocus(Qt::ShortcutFocusReason);
    QTimer::singleShot(0, m_freqEdit, [edit = m_freqEdit]() {
        if (!edit) return;
        edit->setFocus(Qt::ShortcutFocusReason);
        edit->selectAll();
    });
}

bool VfoWidget::cancelDirectEntry()
{
    if (!m_freqStack || !m_freqEdit || m_freqStack->currentIndex() != 1)
        return false;

    m_directEntrySource = "vfo-direct-entry";
    if (m_slice)
        m_freqEdit->setText(QString::number(m_slice->frequency(), 'f', 6));
    m_freqStack->setCurrentIndex(0);
    m_freqEdit->clearFocus();
    return true;
}

void VfoWidget::syncFromSlice()
{
    if (!m_slice) return;
    m_updatingFromModel = true;

    updateAntennaButton(m_rxAntBtn, m_slice->rxAntenna(), false);
    updateAntennaButton(m_txAntBtn, m_slice->txAntenna(), true);
    updateTxBadgeStyle(m_slice->isTxSlice());
    {
        QSignalBlocker b(m_lockVfoBtn);
        m_lockVfoBtn->setChecked(m_slice->isLocked());
        m_lockVfoBtn->setText(m_slice->isLocked() ? "\xF0\x9F\x94\x92" : "\xF0\x9F\x94\x93");
    }
    applySliceBadgeLook();
    updateFreqLabel();
    updateCaptureStatus();
    updateFilterLabel();

    // Mode tab
    m_tabBtns[2]->setText(fdvShown() ? QStringLiteral("FDV") : m_slice->mode());
    updateModeTab();

    // Audio
    m_afGainSlider->setValue(static_cast<int>(m_slice->audioGain()));
    m_panSlider->setValue(m_slice->audioPan());
    {
        QSignalBlocker sb(m_muteBtn);
        bool muted = m_slice->audioMute();
        m_muteBtn->setChecked(muted);
        applyAudioIcon(m_muteBtn, AudioIcon::Speaker, muted, 16);
        applyAudioIcon(m_tabBtns[0], AudioIcon::Speaker, muted, 16, QColor(kTabLblColor));
    }
    syncSqlVisuals();
    {
        QSignalBlocker sb(m_agcCmb);
        const QString mode = m_slice->receiveAgcMode();
        if (mode == "off") m_agcCmb->setCurrentText("Off");
        else if (mode == "slow") m_agcCmb->setCurrentText("Slow");
        else if (mode == "med") m_agcCmb->setCurrentText("Med");
        else if (mode == "fast") m_agcCmb->setCurrentText("Fast");
    }
    updateAgcSliderFromSlice();

    // ESC (diversity beamforming) — phase in radians, display as degrees
    {
        QSignalBlocker sb(m_escBtn);
        m_escBtn->setChecked(m_slice->escEnabled());
    }
    {
        float gain = m_slice->escGain();
        QSignalBlocker sb(m_escGainSlider);
        m_escGainSlider->setValue(static_cast<int>(gain * 100.0f));
        m_escGainLbl->setText(QString::number(gain, 'f', 2));
        m_phaseKnob->setGain(gain);
    }
    {
        float rad = m_slice->escPhaseShift();
        int deg = static_cast<int>(rad * 180.0f / M_PI) % 360;
        QSignalBlocker sb(m_escPhaseSlider);
        m_escPhaseSlider->setValue(deg / 5);
        m_escPhaseLbl->setText(QString::number(deg) + QChar(0x00B0));
        m_phaseKnob->setPhase(rad);
    }
    syncEscPanelVisibility();

    // DSP
    auto syncDsp = [](QPushButton* btn, bool on) {
        QSignalBlocker sb(btn); btn->setChecked(on);
    };
    syncDsp(m_nbBtn,  m_slice->nbOn());
    refreshNbControls();
    syncDsp(m_nrBtn,  m_slice->nrOn());
    syncDsp(m_anfBtn, m_slice->anfOn());
    syncDsp(m_nrlBtn, m_slice->nrlOn());
    syncDsp(m_nrsBtn, m_slice->nrsOn());
    syncDsp(m_rnnBtn, m_slice->rnnOn());
    syncDsp(m_nrfBtn, m_slice->nrfOn());
    syncDsp(m_anflBtn, m_slice->anflOn());
    syncDsp(m_anftBtn, m_slice->anftOn());
    syncDsp(m_mnBtn,  m_slice->mnOn());
    syncDsp(m_apfBtn, m_slice->apfOn());

    // Shared DSP-level slider — pick the highest-priority enabled DSP.
    refreshDspLevelTarget();

    // RIT/XIT
    {
        QSignalBlocker sb1(m_ritBtn), sb2(m_xitBtn);
        m_ritBtn->setChecked(m_slice->ritOn());
        m_xitBtn->setChecked(m_slice->xitOn());
    }
    m_ritLabel->setText(QString("%1%2 Hz").arg(m_slice->ritFreq() >= 0 ? "+" : "").arg(m_slice->ritFreq()));
    m_xitLabel->setText(QString("%1%2 Hz").arg(m_slice->xitFreq() >= 0 ? "+" : "").arg(m_slice->xitFreq()));

    // RTTY
    bool isRtty = (m_slice->mode() == "RTTY");
    m_markLabel->setText(QString::number(m_slice->rttyMark()));
    m_shiftLabel->setText(QString::number(m_slice->rttyShift()));
    m_rttyContainer->setVisible(isRtty);
    bool isCw = isCwMode(m_slice->mode());
    bool isDig = (m_slice->mode() == "DIGL" || m_slice->mode() == "DIGU" || m_slice->mode() == "NT");
    bool isFm = isFmRfMode(m_slice->mode());
    bool hasToneControls = hasFmToneControls(m_slice->mode());
    m_tabBtns[1]->setText(isFm ? "OPT" : "DSP");
    m_apfBtn->setVisible(isCw);
    // Mode eligibility only — see the note at the modeChanged handler. This
    // site's ANF rule has no !isFdv term and keeps not having one.
    m_anfModeOk  = !isRtty && !isCw && !isDig && !isFm;
    m_anflModeOk = !isRtty && !isCw && !isDig && !isFm;
    m_anftModeOk = !isRtty && !isCw && !isDig && !isFm;
    // Deliberately wider than the three above — see the modeChanged handler.
    m_mnModeOk = !isFm;
    m_nrModeOk = !isFm;
    m_nbModeOk = !isFm;
    // NRL is available on 6000-series too (#2177)
    m_nrlModeOk = !isFm;
    applyRadioSideDspVisibility();
    refreshNbControls();
    // 8000-series-only firmware DSP filters — shared rule (#2177)
    updateExtendedDspVisibility();
    m_apfContainer->setVisible(isCw);
    m_digContainer->setVisible(isDig && m_slice->mode() != "NT");
    m_fmContainer->setVisible(isFm);
    m_fmToneContainer->setVisible(hasToneControls);
    // CW: radio locks squelch on at fixed level; Digital: not meaningful
    const RadioCapabilities sqlCaps = m_radioModel ? m_radioModel->backendCapabilities()
                                               : RadioCapabilities{};
    const bool squelchAvailable = ModeFilters::squelchAvailableInMode(m_slice->mode(),
        m_radioModel && m_radioModel->isConnected()
                ? (sqlCaps.squelchLevelScale ? &*sqlCaps.squelchLevelScale : nullptr)
                : (m_exclusiveSquelch ? &*m_exclusiveSquelch : nullptr),
        m_radioModel && m_radioModel->isConnected()
            && m_radioModel->backendCapabilities().hasModeIndependentSquelch,
        m_slice->externalReceiveReplacementActive());
    m_sqlBtn->setEnabled(squelchAvailable);
    m_sqlSlider->setEnabled(squelchAvailable);
    if (isFm) {
        QSignalBlocker b1(m_fmToneModeCmb), b2(m_fmToneValueCmb), b3(m_fmOffsetSpin),
            toneRxBlocker(m_fmToneRxValueCmb), dtcsBlocker(m_fmDtcsCodeCmb),
            polarityBlocker(m_fmDtcsPolarityCmb);
        int tmIdx = m_fmToneModeCmb->findData(m_slice->fmToneMode());
        if (tmIdx >= 0) m_fmToneModeCmb->setCurrentIndex(tmIdx);
        configureFmToneControls();
        int tvIdx = m_fmToneValueCmb->findData(m_slice->fmToneValue());
        if (tvIdx >= 0) m_fmToneValueCmb->setCurrentIndex(tvIdx);
        const int rxIdx = m_fmToneRxValueCmb->findData(m_slice->fmToneRxValue());
        if (rxIdx >= 0) {
            m_fmToneRxValueCmb->setCurrentIndex(rxIdx);
        }
        const int dtcsIndex = m_fmDtcsCodeCmb->findData(m_slice->fmDtcsCode());
        if (dtcsIndex < 0) {
            m_fmDtcsCodeCmb->setCurrentIndex(-1);
            m_fmDtcsPolarityCmb->setCurrentIndex(-1);
        } else {
            m_fmDtcsCodeCmb->setCurrentIndex(dtcsIndex);
            const QString polarity = QStringLiteral("%1%2")
                .arg(m_slice->fmDtcsTxReverse() ? QLatin1Char('R') : QLatin1Char('N'))
                .arg(m_slice->fmDtcsRxReverse() ? QLatin1Char('R') : QLatin1Char('N'));
            const int polarityIndex = m_fmDtcsPolarityCmb->findData(polarity);
            if (polarityIndex >= 0) {
                m_fmDtcsPolarityCmb->setCurrentIndex(polarityIndex);
            }
        }
        m_fmOffsetSpin->setValue(m_slice->fmRepeaterOffsetFreq());
        QSignalBlocker b4(m_fmOffsetDown), b5(m_fmSimplexBtn), b6(m_fmOffsetUp);
        const QString& dir = m_slice->repeaterOffsetDir();
        m_fmOffsetDown->setChecked(dir == "down");
        m_fmSimplexBtn->setChecked(dir == "simplex");
        m_fmOffsetUp->setChecked(dir == "up");
    }
    if (isDig) {
        int off = (m_slice->mode() == "DIGL") ? m_slice->diglOffset() : m_slice->diguOffset();
        m_digOffsetLabel->setText(QString::number(off));
    }
    relayoutDspGrid();
    updateDspTabAccent();

    // APF level
    {
        QSignalBlocker sb(m_apfSlider);
        m_apfSlider->setValue(m_slice->apfLevel());
        m_apfValueLbl->setText(QString::number(m_slice->apfLevel()));
        m_apfContainer->setEnabled(m_slice->apfOn());   // slice-switch sync (#4658)
    }

    // DAX
    {
        QSignalBlocker sb(m_daxCmb);
        m_daxCmb->setCurrentIndex(m_slice->daxChannel());
    }

    m_updatingFromModel = false;
    if (m_filterAvailability) { m_filterAvailability->refreshEngaged(); }
    if (m_splitVfo)
        applySplitVfoLayout();   // build 472: nothing above may bring a removed part back
}

void VfoWidget::updateFreqLabel()
{
    if (!m_slice) return;
    if (m_slice->isLockedFeedbackActive()) {
        // ANAN fork build 1053 (operator, 13.12: "when tuning is locked the
        // flag shows Locked instead of the frequency, and the letters k and e
        // are broken"). The label's font is the seven-segment DSEG7, which has
        // no proper K / E. The word is drawn in the 14-segment DSEG14 (bundled
        // and registered with it in main.cpp), which has every letter -- same
        // segment look, size and weight from the label's style sheet.
        m_freqLabel->setText(QStringLiteral(
            "<span style=\"font-family:'DSEG14 Modern';\">LOCKED</span>"));
        // Announce immediately — lock state is user-triggered and infrequent.
        // Suppress repeats while the 500 ms lock-feedback gate is active.
        if (QAccessible::isActive() &&
            m_lastAccessibleFrequencyText != QStringLiteral("LOCKED")) {
            m_lastAccessibleFrequencyText = QStringLiteral("LOCKED");
            QAccessibleValueChangeEvent lockedEvt(m_freqLabel, QStringLiteral("LOCKED"));
            QAccessible::updateAccessibility(&lockedEvt);
        }
        if (m_collapsed && m_collapsedFreqLabel) {
            updateCollapsedFrequencyLabel();
        }
        return;
    }

    long long hz = static_cast<long long>(std::round(m_slice->frequency() * 1e6));
    int mhzPart = static_cast<int>(hz / 1000000);
    int khzPart = static_cast<int>((hz / 1000) % 1000);
    int hzPart  = static_cast<int>(hz % 1000);
    QString freqText = QString("%1.%2.%3")
        .arg(mhzPart)
        .arg(khzPart, 3, 10, QChar('0'))
        .arg(hzPart, 3, 10, QChar('0'));
    m_freqLabel->setText(freqText);
    scheduleFrequencyAnnouncement(freqText);

    // Keep collapsed frequency label in sync
    if (m_collapsed && m_collapsedFreqLabel) {
        updateCollapsedFrequencyLabel();
    }
}

void VfoWidget::updateCollapsedFrequencyLabel()
{
    if (!m_collapsed || !m_collapsedFreqLabel || !m_freqLabel) { return; }
    const bool parked = m_slice && !m_slice->inCapture();
    // Build 1053: the big label's LOCKED is rich text; this one gets the word.
    const QString base = (m_slice && m_slice->isLockedFeedbackActive())
        ? QStringLiteral("LOCKED") : m_freqLabel->text();
    const QString text = parked
        ? base + tr("  OUT OF CAPTURE")
        : base;
    if (m_collapsedFreqLabel->text() != text) {
        m_collapsedFreqLabel->setText(text);
        m_collapsedFreqLabel->adjustSize();
    }
    placeCollapsedLabels();   // build 547
}

// Build 547: the frequency and, under it, the SmartMTR numbers beside the
// collapsed flag. The two together are centred on the flag's name and TX
// badges; alone, the frequency is centred on the flag as before. Both keep to the flag's edge -- the side of the marker and the
// filter.
void VfoWidget::placeCollapsedLabels()
{
    if (!m_collapsed || !m_collapsedFreqLabel)
        return;
    const int gap = 2;
    const int rowGap = 1;
    const QSize fs = m_collapsedFreqLabel->sizeHint();
    const bool withValue = m_collapsedValueLabel && !m_collapsedValueLabel->isHidden();
    const QSize vs = withValue ? m_collapsedValueLabel->sizeHint() : QSize(0, 0);
    const int total = fs.height() + (withValue ? rowGap + vs.height() : 0);
    // The badges are painted from y = 4 to y = 42 of the 44 px (paintEvent):
    // the pair is centred on them; the frequency alone stays where it was.
    const int top = withValue ? pos().y() + 4 + (38 - total) / 2
                              : pos().y() + (height() - total) / 2;
    const int nearLeft = pos().x() - gap;              // labels end here
    const int nearRight = pos().x() + COLLAPSED_W + gap; // or start here
    m_collapsedFreqLabel->move(m_lastOnLeft ? nearLeft - fs.width() : nearRight, top);
    if (withValue) {
        m_collapsedValueLabel->move(m_lastOnLeft ? nearLeft - vs.width() : nearRight,
                                    top + fs.height() + rowGap);
        m_collapsedValueLabel->raise();
    }
}

void VfoWidget::updateCaptureStatus()
{
    if (!m_captureStatusLabel) { return; }
    const bool parked = m_slice && !m_slice->inCapture();
    const bool showExpanded = parked && !m_collapsed;
    if ((!m_captureStatusLabel->isHidden()) != showExpanded) {
        m_captureStatusLabel->setVisible(showExpanded);
    }
    updateCollapsedFrequencyLabel();
    if (m_freqLabel) {
        const QString description = parked
            ? tr("Out of capture. This slice is parked; audio and decoders are inactive.")
            : QString();
        if (m_freqLabel->accessibleDescription() == description) { return; }
        m_freqLabel->setAccessibleDescription(description);
    }
    if (QAccessible::isActive() && m_freqLabel) {
        QAccessibleEvent event(m_freqLabel, QAccessible::DescriptionChanged);
        QAccessible::updateAccessibility(&event);
        QAccessibleEvent group(this, QAccessible::NameChanged);
        QAccessible::updateAccessibility(&group);
    }
}

void VfoWidget::scheduleFrequencyAnnouncement(const QString& text)
{
    if (!QAccessible::isActive()) return;
    m_pendingAccessibleFrequencyText = text;
    m_accessibleFrequencyTimer.start(300);  // restart on each tune step; fires once settled
}

void VfoWidget::updateFilterLabel()
{
    if (!m_slice) return;
    // Adaptive RX filter: show "AUTO" while a confident live fit is applied
    // (RFC #3878). Otherwise the normal width readout — feature off, or the
    // weak-signal fallback to the operator's selected filter.
    if (m_slice->adaptiveFilterEnabled() && m_slice->adaptiveActive()) {
        m_filterWidthLbl->setText(QStringLiteral("AUTO"));
        return;
    }
    // Single source of truth with the RX applet's filter readout to keep both
    // labels in sync — they previously drifted (#794, #1225, #2197).
    m_filterWidthLbl->setText(RxApplet::formatFilterWidth(
        m_slice->filterLow(), m_slice->filterHigh(), m_slice->mode()));
}

void VfoWidget::relayoutDspGrid()
{
    // Remove all widgets from the grid (without deleting them)
    // ANAN port: ANF sits before NB in the row (operator, 09.11).
    QPushButton* all[] = {m_nrBtn, m_anfBtn, m_nbBtn, m_apfBtn, m_nrlBtn,
                          m_nrsBtn, m_rnnBtn, m_nrfBtn, m_anflBtn, m_anftBtn,
                          m_mnBtn};
    for (auto* btn : all)
        m_dspGrid->removeWidget(btn);
    if (m_aetherLauncherRow)
        m_dspGrid->removeWidget(m_aetherLauncherRow);

    // Re-add only non-hidden buttons in 4-column rows
    int col = 0, row = 0;
    for (auto* btn : all) {
        if (!btn->isHidden()) {
            m_dspGrid->addWidget(btn, row, col);
            if (++col >= 4) { col = 0; ++row; }
        }
    }
    // Client-side launchers, AetherRX then AetherTX, side by side and always
    // the same width. Their row container spans every column the toggles
    // left free on this row and the pair split it evenly, so a three-cell
    // remainder is filled edge to edge rather than leaving a cell empty. A
    // row with fewer than two cells left wraps to a fresh one first.
    if (m_aetherLauncherRow) {
        if (col > 2) { col = 0; ++row; }
        m_dspGrid->addWidget(m_aetherLauncherRow, row, col, 1, 4 - col);
    }
}

// ── Shared DSP level slider ───────────────────────────────────────────────────

void VfoWidget::pushDspLevelTarget(DspLevelTarget t)
{
    if (t == LvlNone) return;
    m_dspLevelStack.removeAll(t);
    m_dspLevelStack.append(t);
    setDspLevelTarget(t);
}

void VfoWidget::popDspLevelTarget(DspLevelTarget t)
{
    m_dspLevelStack.removeAll(t);
    if (m_dspLevelTarget == t) {
        if (!m_dspLevelStack.isEmpty())
            setDspLevelTarget(m_dspLevelStack.last());
        else
            setDspLevelTarget(LvlNone);
    }
}

void VfoWidget::setDspLevelTarget(DspLevelTarget t)
{
    m_dspLevelTarget = t;
    if (!m_dspLevelRow) return;
    const bool showLevelRow = t != LvlNone && m_slice;
    const bool visibilityChanged = m_dspLevelRow->isHidden() == showLevelRow;
    m_dspLevelRow->setVisible(showLevelRow);
    if (!showLevelRow) {
        if (visibilityChanged && m_activeTab == 1 && m_tabStack->isVisible()) {
            QTimer::singleShot(0, this, [this] { relayoutToCurrentContent(); });
        }
        return;
    }
    int level = 0;
    QString name;
    switch (t) {
        case LvlNR:   level = m_slice->nrLevel();   name = "NR";   break;
        case LvlNB:   level = m_slice->nbLevel();   name = "NB";   break;
        case LvlAnf:  level = m_slice->anfLevel();  name = "ANF";  break;
        case LvlNrl:  level = m_slice->nrlLevel();  name = "NRL";  break;
        case LvlNrs:  level = m_slice->nrsLevel();  name = "NRS";  break;
        case LvlNrf:  level = m_slice->nrfLevel();  name = "NRF";  break;
        case LvlAnfl: level = m_slice->anflLevel(); name = "ANFL"; break;
        // "POS", not "MN" — the slider under this label moves the notch
        // across the passband rather than deepening it, and every other
        // target it shares uses it as an amount.
        case LvlMn:   level = m_slice->mnLevel();   name = "POS";  break;
        case LvlNone: return;
    }
    m_dspLevelLabel->setText(name);
    m_dspLevelSlider->setAccessibleName(tr("%1 level").arg(name));
    {
        QSignalBlocker b(m_dspLevelSlider);
        m_dspLevelSlider->setRange(0, t == LvlNrs ? m_slice->nrsLevelMaximum() : 100);
        m_dspLevelSlider->setValue(level);
    }
    m_dspLevelValue->setText(QString::number(level));
    if (m_filterAvailability) { m_filterAvailability->refreshEngaged(); }
    if (visibilityChanged && m_activeTab == 1 && m_tabStack->isVisible()) {
        QTimer::singleShot(0, this, [this] { relayoutToCurrentContent(); });
    }
}

void VfoWidget::refreshDspLevelTarget()
{
    m_dspLevelStack.clear();
    if (!m_slice) {
        setDspLevelTarget(LvlNone);
        return;
    }
    // Seed the activation stack from current slice state in priority
    // order (NR, NB, ANF, NRL, NRS, NRF, ANFL) — we have no record of
    // the radio's actual click order, so use the priority sequence as
    // a deterministic fallback.  Most recent (last in stack) becomes
    // the active target.
    auto isOn = [this](DspLevelTarget t) {
        if (!m_slice) return false;
        switch (t) {
            case LvlNR:   return m_slice->nrOn();
            case LvlNB:   return m_slice->nbOn();
            case LvlAnf:  return m_slice->anfOn();
            case LvlNrl:  return m_slice->nrlOn();
            case LvlNrs:  return m_slice->nrsOn();
            case LvlNrf:  return m_slice->nrfOn();
            case LvlAnfl: return m_slice->anflOn();
            case LvlMn:   return m_slice->mnOn();
            case LvlNone: return false;
        }
        return false;
    };
    for (auto t : { LvlNR, LvlNB, LvlAnf, LvlNrl, LvlNrs, LvlNrf, LvlAnfl, LvlMn }) {
        if (isOn(t)) m_dspLevelStack.append(t);
    }
    if (m_dspLevelStack.isEmpty())
        setDspLevelTarget(LvlNone);
    else
        setDspLevelTarget(m_dspLevelStack.last());
}

// ── Mode tab helpers ──────────────────────────────────────────────────────────
//
// The ladders and the width -> edges rule live in ModeFilterPresets now: the EQ
// offers the same widths, and two copies of a rule this fiddly would have
// drifted the first time one of them was corrected.

void VfoWidget::updateModeTab()
{
    if (!m_slice) return;
    const QString& cur = m_slice->mode();

    // Sync combo
    {
        QSignalBlocker sb(m_modeCombo);
        int idx = m_modeCombo->findText(cur);
        if (idx >= 0) m_modeCombo->setCurrentIndex(idx);
    }

    // Update quick-mode button labels and active state
    updateQuickModeButtons();

    // Load custom filter presets from AppSettings, fall back to defaults.
    // Storage: "width,width,lo:hi,width,..." — "lo:hi" entries override
    // mode-rule recompute and apply explicit edges directly. (#2259)
    QString fkey = QStringLiteral("FilterPresets_%1").arg(cur);
    QString saved = AppSettings::instance().value(fkey, "").toString();
    m_filterWidths.clear();
    m_filterCustomLo.clear();
    m_filterCustomHi.clear();
    if (m_radioFilterWidths.isEmpty() && !saved.isEmpty()
        && ModeFilters::fmFilterAdjustable(m_slice->mode(),
               m_receiveFilterControl ? &*m_receiveFilterControl : nullptr, false)) {
        for (const auto& s : saved.split(',', Qt::SkipEmptyParts)) {
            if (s.contains(':')) {
                const auto parts = s.split(':');
                if (parts.size() != 2) continue;
                bool okLo, okHi;
                int lo = parts[0].toInt(&okLo);
                int hi = parts[1].toInt(&okHi);
                if (!okLo || !okHi || hi <= lo || !acceptsFilterEdges(lo, hi)) {
                    continue;
                }
                m_filterWidths.append(hi - lo);
                m_filterCustomLo.append(lo);
                m_filterCustomHi.append(hi);
            } else {
                bool ok;
                int w = s.toInt(&ok);
                if (!ok || w <= 0) continue;
                const ModeFilters::Edges edges = ModeFilters::edgesForWidth(
                    m_slice->mode(), w,
                    {m_slice->diguOffset(), m_slice->diglOffset(), m_slice->rttyShift()});
                if (!acceptsFilterEdges(edges.lo, edges.hi)) {
                    continue;
                }
                m_filterWidths.append(w);
                m_filterCustomLo.append(INT_MIN);
                m_filterCustomHi.append(INT_MIN);
            }
        }
    }
    if (m_filterWidths.isEmpty()) {
        m_filterWidths = defaultFilterWidths(cur);
        m_filterCustomLo.fill(INT_MIN, m_filterWidths.size());
        m_filterCustomHi.fill(INT_MIN, m_filterWidths.size());
    }
    // A RADIO-DECLARED LADDER WINS OVER BOTH, and it is checked last so it
    // overrides the saved presets as well as the mode defaults. Those presets
    // belong to a radio whose passband is continuous; on hardware with three
    // fixed IF filters they are eight buttons for three filters, five of which
    // snap onto a neighbour and appear to do nothing. Custom edges go with
    // them — there is no edge to customise on a fixed filter — which is also
    // what keeps the parallel arrays from being indexed past their end.
    if (!m_radioFilterWidths.isEmpty()) {
        m_filterWidths = m_radioFilterWidths;
        m_filterCustomLo.fill(INT_MIN, m_filterWidths.size());
        m_filterCustomHi.fill(INT_MIN, m_filterWidths.size());
    }
    rebuildFilterButtons();

    // The filter-preset grid's row count changes with mode (FM has no preset
    // grid; voice modes have 2+ rows). Rebuilding it here changes the mode-tab
    // page height, but the synchronous relayout on the same turn can read a
    // stale page sizeHint before the new grid geometry settles — leaving the
    // panel too short when growing back (FM -> LSB/USB), so the filter rows
    // overflow the flag. Defer a relayout to the next event-loop turn, once the
    // rebuilt grid is fully laid out, so the panel resizes to fit. (#3853)
    if (m_tabStack && m_tabStack->isVisible()) {
        QTimer::singleShot(0, this, [this] { relayoutToCurrentContent(); });
    }
}

void VfoWidget::updateQuickModeButtons()
{
    const QString cur = m_slice ? m_slice->mode() : QString();
    // Build 329: a button whose mode this radio does not offer is disabled.
    const QStringList offered = m_slice ? m_slice->modeList() : QStringList{};

    for (int i = 0; i < kQuickModeButtons; ++i) {
        if (!m_quickModeBtns[i]) continue;
        const QString& assign = m_quickModeAssign[i];

        // Determine label and active state
        QString label = assign;
        bool active = (cur == assign);
        // Build 340 (operator, 13.11: "in FDV I cannot switch to SSB with the
        // button, it thinks it is in SSB already"): FreeDV rides the
        // receiver's USB / LSB, and that button was the lit one, so a press
        // on it was a press on the active mode. FDV is a mode of its own
        // here: its button is the lit one and USB / LSB are not, so a press
        // on them leaves FreeDV for that sideband.
        const bool fdvOn = fdvShown();
        if (fdvOn)
            active = (assign == QLatin1String("FDV"));
        // Build 336: after a sideband swap with no button of its own (e.g.
        // only a USB button), the swapped button stays lit and shows the
        // mode in use, so a click still swaps back.
        if (!fdvOn && !active && !cur.isEmpty() && sidebandPartner(assign) == cur) {
            bool owned = false;
            for (int j = 0; j < kQuickModeButtons; ++j)
                owned = owned || (m_quickModeBtns[j] && m_quickModeAssign[j] == cur);
            if (!owned) {
                active = true;
                label = cur;
            }
        }

        m_quickModeBtns[i]->setText(label);
        m_quickModeBtns[i]->setToolTip(sidebandPartner(assign).isEmpty()   // build 336
            ? tr("Click: this mode. Right-click: choose the button's mode.")
            : tr("Click: this mode; click again: the other sideband. "
                 "Right-click: choose the button's mode."));
        QSignalBlocker sb(m_quickModeBtns[i]);
        m_quickModeBtns[i]->setChecked(active);
        bool available = true;
        if (!offered.isEmpty()) {
            if (assign == QLatin1String("FTX"))   // build 380: not a mode of the radio's list
                available = true;
#ifdef HAVE_RADE
            else if (assign == "FDV")
                available = true;
#endif
            else
                available = offered.contains(assign);
        }
        m_quickModeBtns[i]->setEnabled(available);
    }
}

QString VfoWidget::sidebandPartner(const QString& mode)
{
    // Build 336: the mode on the other sideband, empty when there is none.
    static const char* kPairs[][2] = {{"USB", "LSB"}, {"DIGU", "DIGL"}, {"CW", "CWL"}, {"CWU", "CWL"}};
    for (const auto& pr : kPairs) {
        if (mode == QLatin1String(pr[0]))
            return QString::fromLatin1(pr[1]);
        if (mode == QLatin1String(pr[1]))
            return QString::fromLatin1(pr[0]);
    }
    return {};
}

QString VfoWidget::quickModeKey(int slot)
{
    // Slot 0 is the button that replaced the dropdown; 1..3 are the old
    // ModeButton0..2; the second row is ModeButton4..7.
    if (slot == 0)
        return QStringLiteral("ModeButton3");
    if (slot <= 3)
        return QStringLiteral("ModeButton%1").arg(slot - 1);
    return QStringLiteral("ModeButton%1").arg(slot);
}

QStringList VfoWidget::quickModeChoices() const
{
    QStringList modes = m_slice ? m_slice->modeList() : QStringList{};
    if (modes.isEmpty())
        modes = {"USB", "LSB", "CW", "AM", "SAM", "FM", "NFM", "DFM", "DSTR",
                 "RTTY", "DIGU", "DIGL"};
    modes = filterUnavailableDigitalVoiceModes(modes);
    // Build 353 (operator, 13.11: "the list is redundant: remove CWL, one SSB
    // in place of USB and LSB"): the other sideband is a second click on the
    // button, so the list needs one entry per pair. SSB stands where the
    // first of USB / LSB stood; CWL is reached from CW.
    {
        const bool ssb = modes.contains("USB") || modes.contains("LSB");
        int at = -1;
        for (int k = 0; k < modes.size(); ++k) {
            if (modes[k] == QLatin1String("USB") || modes[k] == QLatin1String("LSB")) {
                at = k;
                break;
            }
        }
        modes.removeAll(QStringLiteral("USB"));
        modes.removeAll(QStringLiteral("LSB"));
        if (ssb)
            modes.insert(std::clamp(at, 0, static_cast<int>(modes.size())), QStringLiteral("SSB"));
        if (modes.contains("CW") || modes.contains("CWU"))
            modes.removeAll(QStringLiteral("CWL"));
        // Build 450 (operator, 16.11): DIGU / DIGL are one "DIGI" entry where
        // the first of them stood (a second click swaps the sideband, as for
        // SSB), and DSB is not offered.
        const bool dig = modes.contains("DIGU") || modes.contains("DIGL");
        int digAt = -1;
        for (int k = 0; k < modes.size(); ++k) {
            if (modes[k] == QLatin1String("DIGU") || modes[k] == QLatin1String("DIGL")) {
                digAt = k;
                break;
            }
        }
        modes.removeAll(QStringLiteral("DIGU"));
        modes.removeAll(QStringLiteral("DIGL"));
        if (dig)
            modes.insert(std::clamp(digAt, 0, static_cast<int>(modes.size())), QStringLiteral("DIGI"));
        modes.removeAll(QStringLiteral("DSB"));
    }
#ifdef HAVE_RADE
    if (!modes.contains("FDV"))
        modes << QStringLiteral("FDV");
#endif
    if (!modes.contains("FTX"))   // build 380
        modes << QStringLiteral("FTX");
    return modes;
}

QString VfoWidget::formatFilterLabel(int hz)
{
    if (hz >= 1000) return QString("%1K").arg(hz / 1000.0, 0, 'f', (hz % 1000) ? 1 : 0);
    return QString::number(hz);
}

void VfoWidget::updateAgcSliderFromSlice()
{
    if (!m_slice || !m_agcTSlider || !m_agcValueLbl) return;

    const bool connected = m_radioModel && m_radioModel->isConnected();
    const RadioCapabilities backendCaps = connected
        ? m_radioModel->backendCapabilities() : RadioCapabilities{};
    const bool modeAvailable = !connected || m_slice->externalReceiveReplacementActive()
        || !backendCaps.receiveDspControl
        || backendCaps.receiveDspControl->supports(ReceiveDspControl::Feature::Agc, m_slice->mode());
    const bool available = modeAvailable && (!connected || m_slice->externalReceiveReplacementActive()
        || backendCaps.hasAgcThreshold);
    m_agcTSlider->setEnabled(available);
    m_agcValueLbl->setEnabled(available);
    const RadioCapabilities caps = connected && !m_slice->externalReceiveReplacementActive()
        ? m_radioModel->backendCapabilities() : RadioCapabilities{};
    setAgcModeAvailability(m_agcCmb, caps.agcModes);
    m_agcCmb->setEnabled(modeAvailable);
    m_agcCmb->setAccessibleDescription(modeAvailable ? tr("Automatic gain control speed")
        : tr("AGC is unavailable in this receive mode"));
    m_agcTSlider->setAccessibleDescription(available ? tr("Receive AGC gain control")
        : tr("AGC threshold and off level are unavailable in this receive mode"));
    const bool agcOff = (m_slice->receiveAgcMode() == "off");
    const int minimum = agcOff ? 0 : agcThresholdMinimum();
    const int maximum = agcOff ? 100 : agcThresholdMaximum();
    const int value = std::clamp(
        agcOff ? m_slice->receiveAgcOffLevel()
               : m_slice->receiveAgcThreshold(),
        minimum, maximum);

    QSignalBlocker blocker(m_agcTSlider);
    m_agcTSlider->setRange(minimum, maximum);
    m_agcTSlider->setValue(value);
    m_agcTSlider->setToolTip(!available
        ? tr("AGC threshold and off level are unavailable on this radio")
        : agcOff ? QString("AGC Off Level: %1 dB").arg(value)
        : QString("AGC Threshold: %1 dB").arg(value));
    m_agcTSlider->setAccessibleName(agcOff ? "AGC off level" : "AGC threshold");
    m_agcValueLbl->setText(QString::number(value));
    if (available)
        applyAnanAgcAuto();
}

void VfoWidget::rebuildFilterButtons()
{
    const auto createFilterButton = [this](const QString& label) {
        auto* button = new QPushButton(label, this);
        button->setFixedHeight(26);
        AetherSDR::ButtonStyles::apply(button, "vfo.mode");
        return button;
    };
    for (auto* btn : m_filterBtns) delete btn;
    m_filterBtns.clear();
    delete m_filterUnavailable;
    m_filterUnavailable = nullptr;
    if (m_filterAvailability) {
        m_filterAvailability->refreshEngaged();
    }
    if (m_slice && m_filterWidths.isEmpty()
        && !ModeFilters::fmFilterAdjustable(m_slice->mode(),
               m_receiveFilterControl ? &*m_receiveFilterControl : nullptr,
               !m_radioFilterWidths.isEmpty())) {
        m_filterUnavailable = createFilterButton(tr("Filter unavailable"));
        m_filterUnavailable->setAccessibleName(tr("Receive filter"));
        m_filterGrid->addWidget(m_filterUnavailable, 0, 0, 1, 4);
        if (m_filterAvailability) {
            m_filterAvailability->registerWidget(m_filterUnavailable,
                tr("This receiver does not support adjustable filters in this mode"),
                [](bool, const RadioCapabilities&) { return false; });
        }
    }
    // Remove autotune row if it exists (re-added for CW). Delete the
    // container — its children ("Autotune:" label, buttons) go with it.
    if (m_autotuneContainer) {
        delete m_autotuneContainer;
        m_autotuneContainer = nullptr;
        m_autotuneOnceBtn = nullptr;
        m_autotuneLoopBtn = nullptr;
        m_zeroBeatBtn = nullptr;
    }
    // Remove marker-style buttons if they exist (re-added for CW only, #1526)
    if (m_markerThicknessBtn) { delete m_markerThicknessBtn; m_markerThicknessBtn = nullptr; }
    if (m_edgesBtn)           { delete m_edgesBtn;           m_edgesBtn = nullptr; }
    // Remove the adaptive-filter control group (re-added for SSB only, RFC #3878).
    if (m_adaptive) { delete m_adaptive; m_adaptive = nullptr; }

    for (int i = 0; i < m_filterWidths.size(); ++i) {
        const int w = m_filterWidths[i];
        const bool stablePresets =
            hasCompleteRxFilterPresets(m_radioFilterControl, m_filterWidths.size());
        const RxFilterPreset preset = stablePresets
            ? m_radioFilterControl.presets.at(i) : RxFilterPreset{};
        auto* btn = createFilterButton(stablePresets ? preset.label : formatFilterLabel(w));
        if (stablePresets) {
            btn->setToolTip(QStringLiteral("%1: %2 receive bandwidth")
                                .arg(preset.label, formatFilterLabel(preset.widthHz)));
            btn->setAccessibleName(QStringLiteral("Receive filter %1")
                                       .arg(preset.label));
        }
        btn->setCheckable(true);
        connect(btn, &QPushButton::clicked, this,
                [this, i, stablePresets, preset](bool) {
            if (!m_slice) {
                return;
            }
            if (stablePresets) {
                if (m_radioModel) {
                    m_radioModel->selectRadioFilterPreset(m_slice->sliceId(), preset.id);
                }
                return;
            }
            if (m_filterCustomLo[i] != INT_MIN) {
                // Custom edges from right-click → "Set Custom Edges..."
                if (acceptsFilterEdges(m_filterCustomLo[i], m_filterCustomHi[i])) {
                    m_slice->setFilterWidth(m_filterCustomLo[i], m_filterCustomHi[i]);
                }
            } else {
                applyFilterPreset(m_filterWidths[i]);
            }
        });

        // Right-click to customize this preset — but ONLY when the presets are
        // the operator's. A radio-declared width is fixed hardware; offering
        // "Set Custom Edges..." there promises a passband the radio cannot be
        // given, and "Reset to Default" would index the mode CSV, which is a
        // different length.
        if (!m_radioFilterWidths.isEmpty()) {
            m_filterGrid->addWidget(btn, i / 4, i % 4);
            m_filterBtns.append(btn);
            continue;
        }
        btn->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(btn, &QPushButton::customContextMenuRequested, this, [this, i, btn](const QPoint& pos) {
            ScopedChildWidget<QMenu> menuOwner(this);
            QMenu& menu = *menuOwner.get();
            // Rebuilding presets deletes btn; old actions must not address the
            // replacement mode's preset arrays after a nested event loop.
            menu.addAction("Set Custom Edges...", btn,
                           [this, i, button = QPointer<QPushButton>(btn)] {
                if (!m_slice) return;
                const QPointer<VfoWidget> self(this);
                const QPointer<SliceModel> slice(m_slice);
                ScopedChildWidget<QDialog> dialogOwner(this);
                QDialog& dlg = *dialogOwner.get();
                dlg.setWindowTitle("Set Custom Filter Edges");
                auto* form = new QFormLayout(&dlg);
                auto* loSpin = new QSpinBox(&dlg);
                auto* hiSpin = new QSpinBox(&dlg);
                loSpin->setRange(-20000, 20000);
                hiSpin->setRange(-20000, 20000);
                loSpin->setSingleStep(50);
                hiSpin->setSingleStep(50);
                loSpin->setSuffix(" Hz");
                hiSpin->setSuffix(" Hz");
                int curLo = m_filterCustomLo[i] != INT_MIN
                                ? m_filterCustomLo[i] : m_slice->filterLow();
                int curHi = m_filterCustomHi[i] != INT_MIN
                                ? m_filterCustomHi[i] : m_slice->filterHigh();
                loSpin->setValue(curLo);
                hiSpin->setValue(curHi);
                form->addRow("Low edge:", loSpin);
                form->addRow("High edge:", hiSpin);
                auto* btns = new QDialogButtonBox(
                    QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
                QObject::connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
                QObject::connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
                form->addRow(btns);
                const int result = dlg.exec();
                if (!self || !dialogOwner || !button || !slice
                    || self->m_slice != slice.data() || result != QDialog::Accepted) {
                    return;
                }
                int lo = loSpin->value();
                int hi = hiSpin->value();
                if (hi <= lo || !acceptsFilterEdges(lo, hi)) {
                    return;
                }
                m_filterCustomLo[i] = lo;
                m_filterCustomHi[i] = hi;
                m_filterWidths[i] = hi - lo;
                saveFilterPresets();
                rebuildFilterButtons();
                m_slice->setFilterWidth(lo, hi);
            });
            menu.addAction("Reset to Default", btn, [this, i] {
                if (!m_slice) return;
                const QVector<int> factory = defaultFilterWidths(m_slice->mode());
                if (i >= factory.size()) return;
                m_filterWidths[i] = factory[i];
                m_filterCustomLo[i] = INT_MIN;
                m_filterCustomHi[i] = INT_MIN;
                saveFilterPresets();
                rebuildFilterButtons();
                applyFilterPreset(m_filterWidths[i]);
            });
            menu.exec(btn->mapToGlobal(pos));
        });

        m_filterBtns.append(btn);
        m_filterGrid->addWidget(btn, i / 4, i % 4);
    }

    // ANAN fork build 329 (operator, 12.11): the Marker and Filter Edge
    // buttons moved to the panadapter's right-click menu ("VFO Marker" and
    // "Filter Edge", under Center Lock); setMarkerWidth/setFilterEdgesHidden
    // stay the per-slice state behind them.

    // ── Adaptive RX filter controls (SSB only) — RFC #3878 ───────────────
    // Built only for USB/LSB; the grid is rebuilt on every mode change, so
    // SSB-only visibility is handled by presence/absence (not setVisible). The
    // controls live in the reusable AdaptiveFilterControls (shared with the RX
    // applet); both stay in sync via the SliceModel.
    // Build 349 (operator, 13.11): not in FreeDV -- its filter is the band of
    // the sub-mode, nothing adapts it.
    if (m_slice && !fdvShown() && (m_slice->mode() == "USB" || m_slice->mode() == "LSB")) {
        const int arow = (m_filterWidths.size() + 3) / 4 + 1;
        m_adaptive = new AdaptiveFilterControls(AdaptiveFilterControls::SecAll,
                                                /*withHeader=*/true, /*compact=*/true,
                                                /*twoColumn=*/true);
        m_adaptive->setSlice(m_slice);
        // Reflow the flag when the control set shows/hides (same deferred relayout
        // the rest of the flag uses, #3853).
        connect(m_adaptive, &AdaptiveFilterControls::sizeChanged, this, [this] {
            if (m_tabStack && m_tabStack->isVisible())
                QTimer::singleShot(0, this, [this] { relayoutToCurrentContent(); });
        });
        m_filterGrid->addWidget(m_adaptive, arow, 0, 1, 4);
    }

    // Add CW autotune row spanning all 4 columns when in CW mode
    if (m_slice && isCwMode(m_slice->mode())) {
        int row = (m_filterWidths.size() + 3) / 4 + 1;

        m_autotuneContainer = new QWidget;
        auto* container = m_autotuneContainer;
        auto* hbox = new QHBoxLayout(container);
        hbox->setContentsMargins(0, 0, 0, 0);
        hbox->setSpacing(4);

        auto* label = new QLabel("Autotune:");
        label->setStyleSheet("QLabel { color: #8898a8; font-size: 11px; }");
        hbox->addWidget(label);

        // btnStyle: in the button-style catalogue (ButtonStyles.cpp), "vfo.autotune" -- build 774.

        if (m_hasSmartSdrPlus) {
            m_autotuneOnceBtn = new QPushButton("Once");
            m_autotuneOnceBtn->setFixedHeight(26);
            AetherSDR::ButtonStyles::apply(m_autotuneOnceBtn, "vfo.autotune");
            connect(m_autotuneOnceBtn, &QPushButton::clicked, this, [this]() {
                emit autotuneOnceRequested();
            });
            hbox->addWidget(m_autotuneOnceBtn, 1);

            m_autotuneLoopBtn = new QPushButton("Loop");
            m_autotuneLoopBtn->setCheckable(true);
            m_autotuneLoopBtn->setFixedHeight(26);
            AetherSDR::ButtonStyles::apply(m_autotuneLoopBtn, "vfo.autotune");
            connect(m_autotuneLoopBtn, &QPushButton::toggled, this, [this](bool on) {
                emit autotuneRequested(on);
            });
            hbox->addWidget(m_autotuneLoopBtn, 1);
        } else {
            m_zeroBeatBtn = new QPushButton("Zero Beat");
            m_zeroBeatBtn->setFixedHeight(26);
#ifdef HAVE_CW_RX_BACKENDS
            refreshCwDecoderControls();
#endif
            AetherSDR::ButtonStyles::apply(m_zeroBeatBtn, "vfo.autotune");
            connect(m_zeroBeatBtn, &QPushButton::clicked, this, [this]() {
                emit zeroBeatRequested();
            });
            hbox->addWidget(m_zeroBeatBtn, 1);
        }

        m_filterGrid->addWidget(container, row, 0, 1, 4);
    }

    // The filter presets and the CW autotune / marker / adaptive controls were
    // just recreated — give the fresh buttons the hand cursor too (#4036).
    applyInteractiveCursors();

    updateFilterHighlight();
}

#ifdef HAVE_CW_RX_BACKENDS
void VfoWidget::refreshCwDecoderControls()
{
    if (!m_zeroBeatBtn) { return; }
    const bool selected = CwDecodeSettings::neuralSelected();
    m_zeroBeatBtn->setEnabled(!selected);
    const QString reason = selected
        ? tr("Zero Beat uses ggmorse's pitch estimate; neural decoder pitch is not used") : QString{};
    m_zeroBeatBtn->setToolTip(reason);
    m_zeroBeatBtn->setAccessibleDescription(reason);
}
#endif

void VfoWidget::updateFilterHighlight()
{
    if (!m_slice) return;

    // Reload presets from AppSettings in case RxApplet changed them.
    // Format mirrors updateModeTab(): "width" or "lo:hi" entries (#2259).
    const QString key = QStringLiteral("FilterPresets_%1").arg(m_slice->mode());
    const QString saved = AppSettings::instance().value(key, "").toString();
    if (m_radioFilterWidths.isEmpty() && !saved.isEmpty()
        && ModeFilters::fmFilterAdjustable(m_slice->mode(),
               m_receiveFilterControl ? &*m_receiveFilterControl : nullptr, false)) {
        QVector<int> loadedWidths;
        QVector<int> loadedLo;
        QVector<int> loadedHi;
        for (const auto& s : saved.split(',', Qt::SkipEmptyParts)) {
            if (s.contains(':')) {
                const auto parts = s.split(':');
                if (parts.size() != 2) continue;
                bool okLo, okHi;
                int lo = parts[0].toInt(&okLo);
                int hi = parts[1].toInt(&okHi);
                if (!okLo || !okHi || hi <= lo || !acceptsFilterEdges(lo, hi)) {
                    continue;
                }
                loadedWidths.append(hi - lo);
                loadedLo.append(lo);
                loadedHi.append(hi);
            } else {
                bool ok;
                int w = s.toInt(&ok);
                if (!ok || w <= 0) continue;
                const ModeFilters::Edges edges = ModeFilters::edgesForWidth(
                    m_slice->mode(), w,
                    {m_slice->diguOffset(), m_slice->diglOffset(), m_slice->rttyShift()});
                if (!acceptsFilterEdges(edges.lo, edges.hi)) {
                    continue;
                }
                loadedWidths.append(w);
                loadedLo.append(INT_MIN);
                loadedHi.append(INT_MIN);
            }
        }
        if (!loadedWidths.isEmpty() && (loadedWidths != m_filterWidths
                || loadedLo != m_filterCustomLo
                || loadedHi != m_filterCustomHi)) {
            m_filterWidths = loadedWidths;
            m_filterCustomLo = loadedLo;
            m_filterCustomHi = loadedHi;
            rebuildFilterButtons();
        }
    }

    if (hasCompleteRxFilterPresets(m_radioFilterControl, m_filterBtns.size())) {
        for (int i = 0; i < m_filterBtns.size(); ++i) {
            QSignalBlocker blocker(m_filterBtns[i]);
            m_filterBtns[i]->setChecked(
                m_radioFilterControl.presets.at(i).id
                == m_radioFilterControl.selectedPresetId);
        }
        return;
    }

    const int width = m_slice->filterHigh() - m_slice->filterLow();
    int bestIdx = -1, bestDist = INT_MAX;
    for (int i = 0; i < m_filterWidths.size(); ++i) {
        int dist = std::abs(width - m_filterWidths[i]);
        if (dist < bestDist) { bestDist = dist; bestIdx = i; }
    }
    if (bestIdx >= 0 && bestDist > m_filterWidths[bestIdx] / 10)
        bestIdx = -1;
    for (int i = 0; i < m_filterBtns.size(); ++i) {
        QSignalBlocker sb(m_filterBtns[i]);
        m_filterBtns[i]->setChecked(i == bestIdx);
    }
}

// ANAN fork build 886: CAT's filter presets (SmartCatProtocol GuiHooks).
bool VfoWidget::catPressFilterPreset(int index)
{
    if (index < 0 || index >= m_filterBtns.size() || !m_filterBtns[index])
        return false;
    m_filterBtns[index]->click();
    return true;
}

int VfoWidget::catLitFilterPreset() const
{
    for (int i = 0; i < m_filterBtns.size(); ++i)
        if (m_filterBtns[i] && m_filterBtns[i]->isChecked())
            return i;
    return -1;
}

void VfoWidget::applyFilterPreset(int widthHz)
{
    if (!m_slice) return;
    const ModeFilters::Edges edges = ModeFilters::edgesForWidth(
        m_slice->mode(), widthHz,
        {m_slice->diguOffset(), m_slice->diglOffset(), m_slice->rttyShift()});
    if (acceptsFilterEdges(edges.lo, edges.hi)) {
        m_slice->setFilterWidth(edges.lo, edges.hi);
    }
}

void VfoWidget::saveFilterPresets()
{
    if (!m_slice) return;
    // NEVER persist a radio-declared ladder as the operator's presets. Doing so
    // would write the Icom's three widths into FilterPresets_<mode> and hand
    // them to the next Flex session, which has eight.
    if (!m_radioFilterWidths.isEmpty()) return;
    QStringList parts;
    for (int i = 0; i < m_filterWidths.size(); ++i) {
        if (m_filterCustomLo[i] != INT_MIN) {
            // Custom edges: emit "lo:hi" so asymmetric setups persist (#2259).
            parts.append(QString("%1:%2").arg(m_filterCustomLo[i]).arg(m_filterCustomHi[i]));
        } else {
            parts.append(QString::number(m_filterWidths[i]));
        }
    }
    auto& s = AppSettings::instance();
    s.setValue(QStringLiteral("FilterPresets_%1").arg(m_slice->mode()),
              parts.join(','));
    s.save();
}

void VfoWidget::setAntennaList(const QStringList& ants)
{
    m_antList = ants;
    updateAntennaButtons();
}

void VfoWidget::setTransmitModel(TransmitModel* txModel)
{
    m_txModel = txModel;
}

void VfoWidget::setRxApplet(RxApplet* rx)
{
    if (m_rxApplet == rx) return;
    m_rxApplet = rx;
    if (!rx) return;

    // Refresh visuals whenever the RxApplet's mode changes, and once now
    // so the freshly-wired widget shows the current shared state.
    connect(rx, &RxApplet::sqlModeChanged, this, [this](int) {
        syncSqlVisuals();
    });
    connect(rx, &RxApplet::sqlAutoAvailabilityChanged, this, [this]() {
        syncSqlVisuals();
    });
    // Auto-margin updates come from RxApplet (or any sibling VfoWidget
    // mirroring it) — reflect them in the slider when we're in Auto mode.
    connect(rx, &RxApplet::autoSqlMarginDbChanged, this, [this](int dB) {
        if (!m_rxApplet || !m_sqlSlider) return;
        if (!mirrorsRxAppletSql()) return;
        if (m_rxApplet->sqlMode() != RxApplet::SqlMode::Auto) return;
        QSignalBlocker b(m_sqlSlider);
        m_sqlSlider->setValue(dB);
        if (m_sqlValueLbl) m_sqlValueLbl->setText(QString::number(dB));
    });
    syncSqlVisuals();
}

bool VfoWidget::mirrorsRxAppletSql() const
{
    return m_rxApplet && m_slice && m_rxApplet->isAttachedToSlice(m_slice);
}

VfoWidget::LocalSqlMode VfoWidget::standaloneSqlMode() const
{
    if (!m_slice || !m_slice->externalReceiveReplacementActive()) {
        return (m_slice && m_slice->receiveSquelchOn())
            ? LocalSqlMode::Manual
            : LocalSqlMode::Off;
    }
    if (m_slice->externalReceiveAutoSquelchOn()) {
        return LocalSqlMode::Auto;
    }
    return m_slice->receiveSquelchOn() ? LocalSqlMode::Manual
                                       : LocalSqlMode::Off;
}

void VfoWidget::cycleStandaloneSqlMode()
{
    if (!m_slice || !m_slice->externalReceiveReplacementActive()) {
        return;
    }

    switch (standaloneSqlMode()) {
    case LocalSqlMode::Off:
        m_slice->setExternalReceiveAutoSquelch(false);
        m_slice->setSquelch(
            true, clampManualSqlLevel(m_slice->receiveSquelchLevel()));
        break;
    case LocalSqlMode::Manual:
        m_slice->setExternalReceiveAutoSquelch(true);
        m_slice->setSquelch(true, autoSqlMarginDb());
        break;
    case LocalSqlMode::Auto:
        m_slice->setExternalReceiveAutoSquelch(false);
        m_slice->setSquelch(false, m_slice->receiveSquelchLevel());
        break;
    }
    syncSqlVisuals();
}

int VfoWidget::autoSqlMarginDb() const
{
    return std::clamp(
        AppSettings::instance().value("AutoSqlMarginDb", "10").toInt(), 5, 20);
}

void VfoWidget::setAutoSqlMarginDb(int dB)
{
    const int margin = std::clamp(dB, 5, 20);
    auto& s = AppSettings::instance();
    s.setValue("AutoSqlMarginDb", QString::number(margin));
    s.save();
    emit autoSqlMarginDbChanged(margin);
    if (m_slice && m_slice->externalReceiveReplacementActive()
        && m_slice->externalReceiveAutoSquelchOn()) {
        m_slice->setSquelch(true, margin);
    }
}

int VfoWidget::manualSqlMaximum() const
{
    return m_slice && m_slice->externalReceiveReplacementActive()
        ? KiwiSdrProtocol::kSquelchUiMaxLevel
        : 100;
}

int VfoWidget::clampManualSqlLevel(int level) const
{
    return std::clamp(level, 0, manualSqlMaximum());
}

int VfoWidget::agcThresholdMinimum() const
{
    return m_slice && m_slice->externalReceiveReplacementActive()
        ? KiwiSdrProtocol::kAgcThresholdMinDb
        : 0;
}

int VfoWidget::agcThresholdMaximum() const
{
    return m_slice && m_slice->externalReceiveReplacementActive()
        ? KiwiSdrProtocol::kAgcThresholdMaxDb
        : 100;
}

int VfoWidget::ananAgcRx() const
{
    // Not on a radio with its own Auto AGC-T (Flex); otherwise always (this
    // fork drives the ANAN), so the row cannot stay hidden waiting for state.
    if (!m_slice || (m_radioModel && m_radioModel->isConnected()
                     && m_radioModel->backendCapabilities().autoAgcThresholdControl))
        return -1;
    if (m_slice->sliceId() == 6 || m_slice->sliceId() == 7)   // build 491: a sub receiver's own unit
        return AetherSDR::anan::AnanUiState::kAgcSubUnit + (m_slice->sliceId() - 6);
    int rx = AetherSDR::anan::AnanUiState::instance().rxForPan(m_slice->panId());
    // Build 491: RX3 / RX4 have their own Auto AGC (units 2 / 3); before,
    // their Auto and NF+ changed receiver 1's.
    if (rx < 0 || rx > 3)
        rx = std::clamp(m_slice->sliceId(), 0, 3);   // before the backend's pan -> receiver map
    return rx;
}

// ANAN-100D port: the Auto button and the NF+ row for the noise-floor AGC.
void VfoWidget::applyAnanAgcAuto()
{
    const int rx = ananAgcRx();
    if (m_agcNfRow && m_agcNfRow->isHidden() == (rx >= 0)) {
        m_agcNfRow->setVisible(rx >= 0);
        relayoutToCurrentContent();
        qInfo().nospace() << "ANAN Auto AGC flag: slice " << (m_slice ? m_slice->sliceId() : -1) << ", pan "
                          << (m_slice ? m_slice->panId() : QString()) << " -> RX" << rx + 1
                          << (rx >= 0 ? ", NF+ row shown" : ", NF+ row hidden");
    }
    if (rx < 0 || !m_autoAgcTButton)
        return;
    const auto& ui = AetherSDR::anan::AnanUiState::instance();
    const bool on = ui.agcAuto[rx];
    const bool agcOff = m_slice && m_slice->receiveAgcMode() == "off";
    if (m_ananAutoShown != int(on)) {
        // Auto changed (here or in RX Control): AGC-T gets its availability
        // back first, then is greyed again below if Auto is on.
        m_ananAutoShown = int(on);
        updateAgcSliderFromSlice();
    }
    {
        const QSignalBlocker b(m_autoAgcTButton);
        m_autoAgcTButton->setEnabled(true);
        m_autoAgcTButton->setChecked(on);
    }
    const QString tip = tr("Auto AGC: the AGC threshold follows the measured noise floor "
                           "(+ NF+ dB), so the noise in the pauses stays at the same level. "
                           "Off: AGC-T sets the gain by hand.");
    m_autoAgcTButton->setToolTip(tip);
    m_autoAgcTButton->setAccessibleDescription(tip);
    if (m_agcNfSlider->value() != ui.agcNfOffsetDb[rx] && !m_agcNfSlider->isSliderDown()) {
        const QSignalBlocker b(m_agcNfSlider);
        m_agcNfSlider->setValue(ui.agcNfOffsetDb[rx]);
        m_agcNfValueLbl->setText(QStringLiteral("%1 dB").arg(ui.agcNfOffsetDb[rx]));
    }
    // Always adjustable (a disabled slider is all but invisible in this
    // theme, operator 04.11): the offset is kept and used once Auto is on.
    m_agcNfSlider->setEnabled(true);
    m_agcNfValueLbl->setEnabled(on && !agcOff);
    // The AGC-T slider is the manual gain; with Auto on it does not act
    // (the AGC off level still does).
    if (on && !agcOff) {
        m_agcTSlider->setEnabled(false);
        m_agcValueLbl->setEnabled(false);
        // The AGC-T slider shows where Auto has put the gain (Thetis moves
        // AGC-T the same way); the operator's own AGC-T is restored with Auto off.
        if (ui.agcAutoT[rx] >= 0) {
            const QSignalBlocker b(m_agcTSlider);
            m_agcTSlider->setValue(std::clamp(ui.agcAutoT[rx], m_agcTSlider->minimum(),
                                              m_agcTSlider->maximum()));
            m_agcValueLbl->setText(QString::number(ui.agcAutoT[rx]));
            m_agcTSlider->setToolTip(tr("Auto AGC: noise floor %1 dBm / 500 Hz + NF+ %2 dB -> AGC-T %3")
                .arg(ui.agcAutoFloorDbm[rx], 0, 'f', 1).arg(ui.agcNfOffsetDb[rx]).arg(ui.agcAutoT[rx]));
        }
    }
}

void VfoWidget::syncAutoAgcThreshold()
{
    if (ananAgcRx() >= 0) {
        applyAnanAgcAuto();
        return;
    }
    if (m_agcNfRow && !m_agcNfRow->isHidden()) {
        m_agcNfRow->setVisible(false);
        relayoutToCurrentContent();
    }
    const QSignalBlocker blocker(m_autoAgcTButton);
    m_autoAgcTButton->setChecked(m_slice && m_slice->agcThresholdMode()
        == AgcThresholdMode::Automatic);
    if (m_filterAvailability) {
        m_filterAvailability->refreshEngaged();
    }
    const QString reason = m_radioModel
        ? m_radioModel->autoAgcThresholdUnavailableReason(m_slice)
        : tr("Connect a radio to use Auto AGC-T");
    if (!reason.isEmpty()) {
        m_autoAgcTButton->setEnabled(false);
        m_autoAgcTButton->setToolTip(reason);
        m_autoAgcTButton->setAccessibleDescription(reason);
    } else {
        const QString description = m_slice->automaticAgcThresholdActiveOrPending()
            && m_slice->agcThresholdMode() != AgcThresholdMode::Automatic
            ? tr("Waiting for radio Auto AGC-T confirmation. Click again to request manual mode.")
            : tr("Auto AGC-T: automatically adjusts the threshold as band noise changes. "
                 "AGC speed stays independent. Move the slider to return to manual control.");
        m_autoAgcTButton->setToolTip(description);
        m_autoAgcTButton->setAccessibleDescription(description);
    }
}

void VfoWidget::syncSqlVisuals()
{
    if (!m_sqlBtn || !m_sqlSlider) return;
    const auto describeThreshold = qScopeGuard([this] {
        if (!m_exclusiveSquelch || !m_sqlSlider->isEnabled()
            || (m_slice && m_slice->externalReceiveReplacementActive())) { return; }
        const auto& sql = *m_exclusiveSquelch;
        const bool automatic = mirrorsRxAppletSql() && m_rxApplet->sqlMode() == RxApplet::SqlMode::Auto;
        const QString description = automatic
            ? tr("Auto squelch: margin in dB above the measured spectrum noise floor (%1)").arg(sql.unit)
            : tr("Squelch 0–100 maps to %1–%2 %3. A signal above this threshold opens audio.")
                .arg(sql.offsetDb).arg(sql.offsetDb + 100 * sql.dbPerStep).arg(sql.unit);
        m_sqlSlider->setToolTip(description);
        m_sqlSlider->setAccessibleDescription(description);
    });
    // An unavailable button carries the registry's mode reason; leave it.
    const bool sqlReasonOwned = m_filterAvailability
        && m_filterAvailability->stateOf(m_sqlBtn) == ControlAvailability::Unavailable;
    if (!mirrorsRxAppletSql()) {
        if (!sqlReasonOwned) {
            m_sqlBtn->setAccessibleDescription(QString());
        }
        QSignalBlocker b1(m_sqlBtn), b2(m_sqlSlider);
        if (m_slice && m_slice->externalReceiveReplacementActive()) {
            if (m_sqlBtn->isCheckable()) {
                m_sqlBtn->setCheckable(false);
                m_sqlBtn->setChecked(false);
            }
            switch (standaloneSqlMode()) {
            case LocalSqlMode::Off:
                m_sqlBtn->setText("SQL");
                AetherSDR::ButtonStyles::apply(m_sqlBtn, "vfo.dsp.caption");
                m_sqlSlider->setEnabled(false);
                break;
            case LocalSqlMode::Manual:
                m_sqlBtn->setText("SQL");
                AetherSDR::ButtonStyles::apply(m_sqlBtn, "vfo.sql.manual");
                m_sqlSlider->setRange(0, manualSqlMaximum());
                m_sqlSlider->setValue(clampManualSqlLevel(
                    m_slice->receiveSquelchLevel()));
                m_sqlSlider->setEnabled(m_sqlBtn->isEnabled());
                break;
            case LocalSqlMode::Auto:
                m_sqlBtn->setText("AUTO");
                AetherSDR::ButtonStyles::apply(m_sqlBtn, "vfo.sql.auto");
                m_sqlSlider->setRange(5, 20);
                m_sqlSlider->setValue(autoSqlMarginDb());
                m_sqlSlider->setEnabled(m_sqlBtn->isEnabled());
                break;
            }
            m_sqlSlider->setToolTip(
                standaloneSqlMode() == LocalSqlMode::Auto
                    ? QStringLiteral("Auto SQL margin (5-20 dB). dB above "
                                     "the measured noise floor where the "
                                     "squelch gate opens.")
                    : QStringLiteral("Kiwi SQL threshold (0-99, mapped to a "
                                     "signed dB offset from the receiver "
                                     "noise floor). Increase to require a "
                                     "stronger signal before audio opens."));
            if (m_sqlValueLbl) {
                m_sqlValueLbl->setText(QString::number(m_sqlSlider->value()));
            }
            m_sqlSlider->style()->unpolish(m_sqlSlider);
            m_sqlSlider->style()->polish(m_sqlSlider);
            m_sqlSlider->update();
            return;
        }

        if (m_sqlBtn->isCheckable() == false) {
            m_sqlBtn->setCheckable(true);
        }
        const bool on = m_slice && m_slice->receiveSquelchOn();
        const int level = m_slice ? m_slice->receiveSquelchLevel() : 0;
        m_sqlBtn->setText("SQL");
        m_sqlBtn->setChecked(on);
        AetherSDR::ButtonStyles::apply(m_sqlBtn, on ? "vfo.sql.manual" : "vfo.dsp.caption");
        m_sqlSlider->setRange(0, manualSqlMaximum());
        m_sqlSlider->setValue(clampManualSqlLevel(level));
        m_sqlSlider->setEnabled(m_sqlBtn->isEnabled() && on);
        m_sqlSlider->setToolTip(m_slice && m_slice->externalReceiveReplacementActive()
            ? QStringLiteral("Kiwi SQL threshold (0-99, mapped to a signed "
                             "dB offset from the receiver noise floor). "
                             "Increase to require a stronger signal before "
                             "audio opens.")
            : QStringLiteral("Squelch threshold (0-100). Increase to require "
                             "a stronger signal before audio opens."));
        if (m_sqlValueLbl) {
            m_sqlValueLbl->setText(QString::number(m_sqlSlider->value()));
        }
        m_sqlSlider->style()->unpolish(m_sqlSlider);
        m_sqlSlider->style()->polish(m_sqlSlider);
        m_sqlSlider->update();
        return;
    }

    // Take the SQL button out of Qt's built-in checkable behavior while this
    // VFO mirrors the side RX applet; the clicked() handler drives the
    // applet's Off/Manual/Auto cycle explicitly. Inactive VFOs remain
    // checkable and operate directly on their own slice.
    if (m_sqlBtn->isCheckable()) {
        m_sqlBtn->setCheckable(false);
        m_sqlBtn->setChecked(false);
    }

    const auto mode = m_rxApplet->sqlMode();
    if (!sqlReasonOwned) {
        m_sqlBtn->setAccessibleDescription(m_rxApplet->sqlButtonAccessibleDescription());
    }
    // Match RxApplet's three button styles + label so the two surfaces
    // read identically.
    switch (mode) {
    case RxApplet::SqlMode::Off:
        m_sqlBtn->setText("SQL");
        AetherSDR::ButtonStyles::apply(m_sqlBtn, "vfo.dsp.caption");
        break;
    case RxApplet::SqlMode::Manual:
        m_sqlBtn->setText("SQL");
        AetherSDR::ButtonStyles::apply(m_sqlBtn, "vfo.sql.manual");
        break;
    case RxApplet::SqlMode::Auto:
        m_sqlBtn->setText("AUTO");
        AetherSDR::ButtonStyles::apply(m_sqlBtn, "vfo.sql.auto");
        break;
    }
    // Slider swaps role between Manual (Flex 0-100, Kiwi 0-99 signed-offset UI)
    // and Auto (5–20 dB margin).  Block signals during the swap so the resize
    // doesn't fire a phantom valueChanged.
    QSignalBlocker b(m_sqlSlider);
    switch (mode) {
    case RxApplet::SqlMode::Manual: {
        m_sqlSlider->setRange(0, m_rxApplet->sqlManualMaximum());
        m_sqlSlider->setValue(m_rxApplet->sqlManualLevel());
        m_sqlSlider->setEnabled(m_sqlBtn->isEnabled());
        m_sqlSlider->setToolTip(m_slice && m_slice->externalReceiveReplacementActive()
            ? QStringLiteral("Kiwi SQL threshold (0-99, mapped to a signed "
                             "dB offset from the receiver noise floor). "
                             "Increase to require a stronger signal before "
                             "audio opens.")
            : QStringLiteral("Squelch threshold (0-100). Increase to require "
                             "a stronger signal before audio opens."));
        if (m_sqlValueLbl)
            m_sqlValueLbl->setText(QString::number(m_sqlSlider->value()));
        break;
    }
    case RxApplet::SqlMode::Auto: {
        m_sqlSlider->setRange(5, 20);
        m_sqlSlider->setValue(m_rxApplet->autoSqlMarginDb());
        m_sqlSlider->setEnabled(m_sqlBtn->isEnabled());
        m_sqlSlider->setToolTip(
            QStringLiteral("Auto SQL margin (5-20 dB). dB above the measured "
                           "noise floor where the squelch gate opens."));
        if (m_sqlValueLbl)
            m_sqlValueLbl->setText(QString::number(m_sqlSlider->value()));
        break;
    }
    case RxApplet::SqlMode::Off:
        m_sqlSlider->setEnabled(false);
        m_sqlSlider->setToolTip(
            QStringLiteral("Squelch threshold. Increase to require a stronger "
                           "signal before audio opens."));
        break;
    }
    m_sqlSlider->style()->unpolish(m_sqlSlider);
    m_sqlSlider->style()->polish(m_sqlSlider);
    m_sqlSlider->update();
}

// The DAX RX channel count tracks the radio's slice capacity (FlexLib
// ModelCapabilities, Principle I): FLEX-6700 -> 8, 6600/6500/8600 -> 4,
// 6300/6400 -> 2. Offer only what the radio can back, so a smaller model does
// not present dead entries whose slices produce the same silent no-audio the
// runtime bump fixes (#4854 review). The 1..8 wire-path guards stay as the
// upper bound; only this user-facing list follows the radio.
void VfoWidget::populateDaxCombo()
{
    if (!m_daxCmb)
        return;
    const int n = qBound(1, m_radioModel ? m_radioModel->maxSlices() : 8, 8);
    QSignalBlocker block(m_daxCmb);
    // A slice carrying a DAX channel this radio cannot back (e.g. a profile from a
    // larger model opened on a smaller one) shows as Off, not a false in-range
    // channel, so the combo never disagrees with m_slice->daxChannel() (#4854 review).
    const int dc = m_slice ? m_slice->daxChannel() : 0;
    const int want = (dc >= 1 && dc <= n) ? dc : 0;
    m_daxCmb->clear();
    QStringList items{QStringLiteral("Off")};
    for (int i = 1; i <= n; ++i)
        items << QString::number(i);
    m_daxCmb->addItems(items);
    m_daxCmb->setCurrentIndex(want);
}

std::optional<DspParameterResetTarget> VfoWidget::dspParameterResetTarget(int index) const
{
    if (!m_dspResetTarget || index < 0 || index >= m_dspResetTarget->count()) {
        return std::nullopt;
    }
    const QVariant data = m_dspResetTarget->itemData(index);
    if (data.metaType().id() != QMetaType::Int) {
        return std::nullopt;
    }
    const DspParameterResetTarget target = static_cast<DspParameterResetTarget>(data.toInt());
    return validDspParameterResetTarget(target) ? std::optional(target) : std::nullopt;
}

void VfoWidget::updateDspParameterResetControls()
{
    if (!m_dspResetButton || !m_dspResetTarget) {
        return;
    }
    const auto unavailableReason = [this](DspParameterResetTarget target) {
        return m_radioModel
            ? m_radioModel->dspParameterResetUnavailableReason(m_dspResetSlice.data(), m_radioModel->receiveControlSession(), target)
            : tr("Connect to a radio to reset DSP parameters");
    };
    auto* targets = qobject_cast<QStandardItemModel*>(m_dspResetTarget->model());
    if (targets) {
        for (int row = 0; row < m_dspResetTarget->count(); ++row) {
            const std::optional<DspParameterResetTarget> choice = dspParameterResetTarget(row);
            const QString reason = choice ? unavailableReason(*choice) : tr("Select a valid DSP parameter reset target");
            QStandardItem* item = targets->item(row);
            item->setEnabled(reason.isEmpty());
            item->setSelectable(reason.isEmpty());
            item->setData(reason, Qt::ToolTipRole);
            item->setData(reason, Qt::AccessibleDescriptionRole);
        }
    }
    const std::optional<DspParameterResetTarget> target =
        dspParameterResetTarget(m_dspResetTarget->currentIndex());
    const QString scope = target == DspParameterResetTarget::All
        ? tr("Reset every DSP block's parameters, including NB and APF levels. Keeps all on/off states.")
        : tr("Reset the selected algorithm's parameters to radio defaults. Keeps its on/off state.");
    const QString reason = target ? unavailableReason(*target) : tr("Select a valid DSP parameter reset target");
    const QString description = reason.isEmpty() ? scope : reason + QStringLiteral(". ") + scope;
    m_dspResetButton->setEnabled(reason.isEmpty());
    m_dspResetButton->setToolTip(description);
    m_dspResetButton->setAccessibleDescription(description);
    m_dspResetTarget->setToolTip(description);
    m_dspResetTarget->setAccessibleDescription(description + tr(" Selecting a target does not reset it; press Reset to apply."));
}

void VfoWidget::setRadioModel(RadioModel* radioModel)
{
    if (m_radioModel) {
        releaseTransmitFrequencyCheck();
        disconnect(m_radioModel, &RadioModel::connectionStateChanged, this, &VfoWidget::updateDspParameterResetControls);
        disconnect(m_radioModel, &RadioModel::capabilitiesChanged, this, &VfoWidget::updateDspParameterResetControls);
        disconnect(m_radioModel, &RadioModel::infoChanged, this, &VfoWidget::updateDspParameterResetControls);
        disconnect(m_radioModel, &RadioModel::licenseFeaturesChanged, this, &VfoWidget::updateDspParameterResetControls);
        disconnect(m_radioModel, &RadioModel::slotOccupancyChanged, this, &VfoWidget::updateDspParameterResetControls);
        disconnect(m_radioModel, &RadioModel::antennaAliasesChanged,
                   this, &VfoWidget::updateAntennaButtons);
        disconnect(m_radioModel, &RadioModel::infoChanged,
                   this, &VfoWidget::populateDaxCombo);
        disconnect(m_radioModel, &RadioModel::connectionStateChanged,
                   this, &VfoWidget::populateDaxCombo);
        disconnect(m_radioModel, &RadioModel::capabilitiesChanged,
                   this, nullptr);
        disconnect(m_radioModel, &RadioModel::transmitFrequencyCheckChanged,
                   this, nullptr);
        disconnect(m_radioModel, &RadioModel::autoAgcThresholdAvailabilityChanged,
                   this, nullptr);
    }
    delete m_filterAvailability;
    m_filterAvailability = nullptr;
    m_radioModel = radioModel;
    m_dspResetIntentArmed = false;
    if (m_radioModel) {
        connect(m_radioModel, &RadioModel::connectionStateChanged,
                this, &VfoWidget::updateDspParameterResetControls);
        connect(m_radioModel, &RadioModel::capabilitiesChanged,
                this, &VfoWidget::updateDspParameterResetControls);
        connect(m_radioModel, &RadioModel::infoChanged,
                this, &VfoWidget::updateDspParameterResetControls);
        connect(m_radioModel, &RadioModel::licenseFeaturesChanged,
                this, &VfoWidget::updateDspParameterResetControls);
        connect(m_radioModel, &RadioModel::slotOccupancyChanged,
                this, &VfoWidget::updateDspParameterResetControls);
    }
    updateDspParameterResetControls();
    m_receiveFilterControl = m_radioModel && m_radioModel->isConnected()
        ? m_radioModel->backendCapabilities().receiveFilterControl : std::nullopt;
    m_exclusiveSquelch = m_radioModel && m_radioModel->isConnected()
        ? exclusiveSquelchScaleValue(m_radioModel->backendCapabilities().squelchLevelScale) : std::nullopt;
    if (m_radioModel) {
        m_filterAvailability = new ControlAvailabilityRegistry(*m_radioModel, this);
        m_filterAvailability->registerRestriction(m_txAntBtn,
            tr("This radio is receive-only; no transmit antenna is available"),
            [](bool connected, const RadioCapabilities& caps) {
                return !connected || caps.canTransmit;
            });
        m_filterAvailability->registerRestriction(m_rxAntBtn,
            tr("This receiver has one fixed receive input"),
            [this](bool connected, const RadioCapabilities& caps) {
                return !connected || caps.canTransmit || !m_slice
                    || m_slice->rxAntennaList().size() != 1;
            });
        using Feature = ReceiveDspControl::Feature;
        const auto signalAvailable = [this](bool connected, const RadioCapabilities& caps, Feature feature) {
            return !connected || !caps.receiveDspControl
                || (m_slice && caps.receiveDspControl->supports(feature, m_slice->mode()));
        };
        const auto registerSignalControl = [this, signalAvailable](QWidget* widget, Feature feature) {
            m_filterAvailability->registerRestriction(widget,
                tr("This receive control is unavailable in the current mode"),
                [signalAvailable, feature](bool connected, const RadioCapabilities& caps) {
                    return signalAvailable(connected, caps, feature);
                });
        };
        registerSignalControl(m_nbBtn, Feature::Nb);
        registerSignalControl(m_nrBtn, Feature::Nr);
        registerSignalControl(m_anfBtn, Feature::Anf);
        registerSignalControl(m_mnBtn, Feature::ManualNotch);
        registerSignalControl(m_apfBtn, Feature::Apf);
        registerSignalControl(m_apfSlider, Feature::Apf);
        registerSignalControl(m_nbFillCombo, Feature::Nb);
        m_filterAvailability->registerRestriction(m_dspLevelSlider,
            tr("This DSP parameter is unavailable in the current receive mode"),
            [this, signalAvailable](bool connected, const RadioCapabilities& caps) {
                if (!connected || !caps.receiveDspControl) { return true; }
                switch (m_dspLevelTarget) {
                case LvlNB: return signalAvailable(connected, caps, Feature::Nb);
                case LvlNR: return signalAvailable(connected, caps, Feature::Nr);
                case LvlAnf: return signalAvailable(connected, caps, Feature::Anf);
                case LvlMn: return signalAvailable(connected, caps, Feature::ManualNotch);
                default: return true; // Client-chain targets have their own availability rules.
                }
            });
        for (QWidget* widget : m_ritControls) { registerSignalControl(widget, Feature::Rit); }

        m_filterAvailability->registerWidget(m_autoAgcTButton,
            tr("Auto AGC-T requires a connected supported radio, an enabled license, and confirmed slice status"),
            [this](bool, const RadioCapabilities&) {
                return ananAgcRx() >= 0   // ANAN: the noise-floor AGC (applyAnanAgcAuto)
                    || m_radioModel->autoAgcThresholdUnavailableReason(m_slice).isEmpty();
            },
            [this] {
                if (const int rx = ananAgcRx(); rx >= 0)
                    return AetherSDR::anan::AnanUiState::instance().agcAuto[rx];
                return m_slice && m_slice->agcThresholdMode() == AgcThresholdMode::Automatic;
            }, false);
        connect(m_radioModel, &RadioModel::autoAgcThresholdAvailabilityChanged,
                this, &VfoWidget::syncAutoAgcThreshold);
        const auto supportsSquelch = [this](bool connected, const RadioCapabilities& caps) {
            if (!m_slice) {
                return !exclusiveSquelchScale(caps.squelchLevelScale);
            }
            return ModeFilters::squelchAvailableInMode(m_slice->mode(),
                connected && caps.squelchLevelScale ? &*caps.squelchLevelScale : nullptr,
                connected && caps.hasModeIndependentSquelch,
                m_slice->externalReceiveReplacementActive());
        };
        m_filterAvailability->registerWidget(m_sqlBtn,
            tr("Squelch is unavailable in this receive mode"), supportsSquelch,
            [this] { return m_slice && m_slice->receiveSquelchOn(); });
        m_filterAvailability->registerWidget(m_sqlSlider,
            tr("Enable squelch in a supported receive mode to adjust its threshold"),
            [this, supportsSquelch](bool connected, const RadioCapabilities& caps) {
                return supportsSquelch(connected, caps) && (mirrorsRxAppletSql()
                    ? m_rxApplet->sqlMode() != RxApplet::SqlMode::Off
                    : m_slice && m_slice->receiveSquelchOn());
            },
            [this] { return m_slice && m_slice->receiveSquelchOn(); });
    }
    if (m_radioModel) {
        connect(m_radioModel, &RadioModel::antennaAliasesChanged,
                this, &VfoWidget::updateAntennaButtons);
        // Rebuild the DAX list when the radio (hence its capacity) becomes known.
        connect(m_radioModel, &RadioModel::infoChanged,
                this, &VfoWidget::populateDaxCombo);
        connect(m_radioModel, &RadioModel::connectionStateChanged,
                this, &VfoWidget::populateDaxCombo);
        connect(m_radioModel, &RadioModel::capabilitiesChanged, this,
                [this](bool connected, const RadioCapabilities& caps) {
            m_receiveFilterControl = connected ? caps.receiveFilterControl : std::nullopt;
            m_exclusiveSquelch = connected ? exclusiveSquelchScaleValue(caps.squelchLevelScale) : std::nullopt;
            updateAntennaButtons();
            configureRepeaterReverseControl();
            configureFmToneControls();
            updateAgcSliderFromSlice();
            syncFromSlice();
        });
        connect(m_radioModel, &RadioModel::transmitFrequencyCheckChanged, this,
                [this](bool on) {
            if (usesTransmitFrequencyCheck() && m_fmRevBtn) {
                m_fmRevBtn->setDown(on);
            }
        });
    }
    populateDaxCombo();
    updateAntennaButtons();
    configureRepeaterReverseControl();
    configureFmToneControls();
    updateAgcSliderFromSlice();
    syncAutoAgcThreshold();
    if (m_slice) {
        updateModeTab();
    }
}

void VfoWidget::configureFmToneControls()
{
    if (!m_fmToneContainer || !m_fmToneModeCmb || !m_fmToneValueCmb
        || !m_fmToneRxValueCmb || !m_fmDtcsCodeCmb
        || !m_fmDtcsPolarityCmb || !m_fmToneRxContainer
        || !m_fmDtcsContainer || !m_fmLayout) {
        return;
    }
    // ANAN fork build 302: disconnected, the FM controls are openHPSDR's
    // (RadioModel::uiCapabilities), not the permissive Flex set.
    const bool connected = m_radioModel != nullptr;
    const RadioCapabilities caps = connected
        ? m_radioModel->uiCapabilities() : RadioCapabilities{};
    const bool repeaterAvailable = !connected || caps.hasFmRepeaterOffset;
    if (m_fmOffsetSpin) {
        m_fmOffsetSpin->setEnabled(repeaterAvailable);
    }
    if (m_fmOffsetDown) {
        m_fmOffsetDown->setEnabled(repeaterAvailable);
    }
    if (m_fmSimplexBtn) {
        m_fmSimplexBtn->setEnabled(repeaterAvailable);
    }
    if (m_fmOffsetUp) {
        m_fmOffsetUp->setEnabled(repeaterAvailable);
    }
    const FmTonePresentation presentation = connected
        ? caps.fmTonePresentation : FmTonePresentation::Legacy;
    configureCtcssToneComboLabels(
        m_fmToneValueCmb, presentation, FmToneRole::Tx);
    configureCtcssToneComboLabels(
        m_fmToneRxValueCmb, presentation, FmToneRole::Rx);
    const bool modeEligible = m_slice && hasFmToneControls(m_slice->mode());
    const QString selected = m_slice
        ? m_slice->fmToneMode() : m_fmToneModeCmb->currentData().toString();
    const QStringList modes = presentation == FmTonePresentation::Ctcss
        ? caps.fmToneModes : legacyFmToneModes();
    {
        QSignalBlocker blocker(m_fmToneModeCmb);
        m_fmToneModeCmb->clear();
        for (const QString& mode : modes) {
            m_fmToneModeCmb->addItem(fmToneModeDisplayLabel(mode), mode);
        }
        int index = m_fmToneModeCmb->findData(selected);
        if (index < 0 && presentation != FmTonePresentation::Ctcss) {
            index = m_fmToneModeCmb->findData(QStringLiteral("off"));
        }
        m_fmToneModeCmb->setCurrentIndex(index);
    }
    m_fmToneContainer->setVisible(modeEligible
        && presentation != FmTonePresentation::Hidden);
    const QString mode = m_fmToneModeCmb->currentData().toString();
    {
        const int selectedCode = m_slice ? m_slice->fmDtcsCode()
                                         : m_fmDtcsCodeCmb->currentData().toInt();
        QSignalBlocker blocker(m_fmDtcsCodeCmb);
        m_fmDtcsCodeCmb->clear();
        const QString role = fmDtcsCodeRole(mode);
        for (const int code : caps.fmDtcsCodes) {
            m_fmDtcsCodeCmb->addItem(
                QStringLiteral("%1: %2")
                    .arg(role, QStringLiteral("%1").arg(code, 3, 10, QLatin1Char('0'))),
                code);
        }
        const int index = m_fmDtcsCodeCmb->findData(selectedCode);
        m_fmDtcsCodeCmb->setCurrentIndex(index);
    }
    const bool tx = fmToneUsesCtcssTx(mode);
    const bool rx = fmToneUsesCtcssRx(mode);
    const bool dtcs = fmToneUsesDtcs(mode);
    const bool dtcsIsTx = fmToneUsesDtcsTx(mode);
    m_fmLayout->removeWidget(m_fmToneRxContainer);
    m_fmLayout->removeWidget(m_fmDtcsContainer);
    if (dtcsIsTx) {
        m_fmLayout->insertWidget(1, m_fmDtcsContainer);
        m_fmLayout->insertWidget(2, m_fmToneRxContainer);
    } else {
        m_fmLayout->insertWidget(1, m_fmToneRxContainer);
        m_fmLayout->insertWidget(2, m_fmDtcsContainer);
    }
    {
        const bool txReverse = m_slice && m_slice->fmDtcsTxReverse();
        const bool rxReverse = m_slice && m_slice->fmDtcsRxReverse();
        const QString selectedPolarity = QStringLiteral("%1%2")
            .arg(txReverse ? QLatin1Char('R') : QLatin1Char('N'))
            .arg(rxReverse ? QLatin1Char('R') : QLatin1Char('N'));
        QSignalBlocker blocker(m_fmDtcsPolarityCmb);
        m_fmDtcsPolarityCmb->clear();
        for (const FmDtcsPolarityChoice& choice
             : fmDtcsPolarityChoices(mode, txReverse, rxReverse)) {
            m_fmDtcsPolarityCmb->addItem(choice.label, choice.value);
        }
        m_fmDtcsPolarityCmb->setCurrentIndex(
            m_fmDtcsPolarityCmb->findData(selectedPolarity));
    }
    m_fmToneValueCmb->setVisible(modeEligible
        && (presentation == FmTonePresentation::Legacy || tx));
    m_fmToneValueCmb->setEnabled(tx);
    m_fmToneRxValueCmb->setVisible(modeEligible
        && presentation == FmTonePresentation::Ctcss && rx);
    m_fmToneRxValueCmb->setEnabled(rx);
    m_fmToneRxContainer->setVisible(
        modeEligible && presentation == FmTonePresentation::Ctcss && rx);
    m_fmDtcsCodeCmb->setVisible(modeEligible
        && presentation == FmTonePresentation::Ctcss && dtcs);
    m_fmDtcsCodeCmb->setEnabled(dtcs);
    m_fmDtcsPolarityCmb->setVisible(
        modeEligible && presentation == FmTonePresentation::Ctcss && dtcs);
    m_fmDtcsPolarityCmb->setEnabled(dtcs);
    m_fmDtcsContainer->setVisible(
        modeEligible && presentation == FmTonePresentation::Ctcss && dtcs);
}

bool VfoWidget::usesTransmitFrequencyCheck() const
{
    return m_radioModel && m_radioModel->isConnected()
        && m_radioModel->backendCapabilities().hasTransmitFrequencyCheck;
}

void VfoWidget::configureRepeaterReverseControl()
{
    if (!m_fmRevBtn) {
        return;
    }
    const bool xfc = usesTransmitFrequencyCheck();
    if (!xfc) {
        releaseTransmitFrequencyCheck();
    }
    QSignalBlocker blocker(m_fmRevBtn);
    m_fmRevBtn->setText(xfc ? QStringLiteral("XFC") : QStringLiteral("REV"));
    m_fmRevBtn->setAccessibleName(xfc ? QStringLiteral("Transmit frequency check")
                                      : QStringLiteral("Reverse repeater offset"));
    m_fmRevBtn->setCheckable(!xfc);
    m_fmRevBtn->setChecked(false);
    m_fmRevBtn->setDown(xfc && m_radioModel->transmitFrequencyCheck());
    // REV is gated here, not in configureFmToneControls(), because the button is
    // two controls: XFC when the backend has hasTransmitFrequencyCheck (momentary,
    // drives RadioModel::setTransmitFrequencyCheck), otherwise REV (writes
    // SliceModel::setTxOffsetFreq). The capabilities are independent (IC-7300MK2:
    // XFC without duplex), so gate on the personality currently shown.
    const bool connected = m_radioModel != nullptr;   // build 302
    const bool repeaterAvailable = !connected
        || m_radioModel->uiCapabilities().hasFmRepeaterOffset;
    m_fmRevBtn->setEnabled(xfc || repeaterAvailable);
    // AGENTS.md: "unavailable (the radio lacks it, dimmed WITH A STATED
    // REASON)", and the reason "must reach a screen reader via
    // accessibleDescription ... because a tooltip is a mouse affordance that is
    // never announced". Cleared when the control is live so a stale reason
    // cannot be read out over a working button.
    m_fmRevBtn->setAccessibleDescription((xfc || repeaterAvailable)
        ? QString()
        : QStringLiteral("Unavailable: this radio declares no repeater duplex "
                         "offset, so there is nothing for REV to reverse."));
    if (!xfc) {
        m_xfcHeldByThisControl = false;
    }
}

void VfoWidget::releaseTransmitFrequencyCheck()
{
    if (!m_xfcHeldByThisControl) {
        m_xfcHeldByThisControl = false;
        return;
    }
    m_xfcHeldByThisControl = false;
    if (m_fmRevBtn) {
        m_fmRevBtn->setDown(false);
    }
    if (m_radioModel) {
        m_radioModel->setTransmitFrequencyCheck(false);
    }
}

QString VfoWidget::antennaMenuLabel(const QString& token,
                                    const QStringList& options) const
{
    if (!m_radioModel)
        return token;
    return m_radioModel->antennaDisplayName(
        token, m_radioModel->antennaAliasNeedsDisambiguation(token, options));
}

QStringList VfoWidget::rxAntennaOptions() const
{
    if (m_radioModel && m_radioModel->isConnected()
        && !m_radioModel->backendCapabilities().canTransmit && m_slice
        && !m_slice->rxAntennaList().isEmpty()) {
        return m_slice->rxAntennaList();
    }
    QStringList options;
    auto append = [&options](const QString& token) {
        if (!token.isEmpty() && !options.contains(token)) {
            options.append(token);
        }
    };

    if (m_slice) {
        for (const QString& ant : m_slice->rxAntennaList()) {
            append(ant);
        }
    }

    for (const QString& ant : m_antList) {
        append(ant);
    }

    if (m_radioModel) {
        for (const QString& ant : m_radioModel->knownAntennaTokens()) {
            append(ant);
        }
    }

    if (m_slice) {
        append(m_slice->rxAntenna());
    }
    return options;
}

QStringList VfoWidget::txAntennaOptions() const
{
    if (m_radioModel && m_radioModel->isConnected()
        && !m_radioModel->backendCapabilities().canTransmit) { return {}; }
    QStringList options;
    auto append = [&options](const QString& token) {
        if (!token.isEmpty() && !options.contains(token))
            options.append(token);
    };

    if (m_slice && !m_slice->txAntennaList().isEmpty()) {
        for (const QString& ant : m_slice->txAntennaList())
            append(ant);
        append(m_slice->txAntenna());
        return options;
    }

    for (const QString& ant : m_antList) {
        if (likelyTxAntennaFallbackToken(ant))
            append(ant);
    }
    if (m_slice)
        append(m_slice->txAntenna());
    return options;
}

void VfoWidget::updateAntennaButton(QPushButton* button, const QString& token, bool tx)
{
    if (!button)
        return;

    QString effectiveToken = token;
    if (tx && m_radioModel && m_radioModel->isConnected()
        && !m_radioModel->backendCapabilities().canTransmit) {
        effectiveToken = tr("None");
    }
    const QString shortLabel = m_radioModel
        ? m_radioModel->antennaShortDisplayName(effectiveToken, 6)
        : effectiveToken;
    const QFontMetrics fm(button->font());
    constexpr int kMinWidth = 34;
    constexpr int kMaxWidth = 66;
    constexpr int kPad = 12;
    const QString text = fm.elidedText(shortLabel, Qt::ElideRight, kMaxWidth - kPad);
    button->setText(text);
    button->setFixedWidth(qBound(kMinWidth, fm.horizontalAdvance(text) + kPad, kMaxWidth));

    const QString full = m_radioModel
        ? m_radioModel->antennaDisplayName(
              effectiveToken, !m_radioModel->antennaAlias(effectiveToken).isEmpty())
        : effectiveToken;
    button->setToolTip(QStringLiteral("%1 antenna port: %2")
              .arg(tx ? QStringLiteral("Transmit") : QStringLiteral("Receive"),
                   full));
    if (m_filterAvailability) { m_filterAvailability->refreshEngaged(); }
}

void VfoWidget::updateAntennaButtons()
{
    if (!m_slice)
        return;
    updateAntennaButton(m_rxAntBtn, m_slice->rxAntenna(), false);
    updateAntennaButton(m_txAntBtn, m_slice->txAntenna(), true);
}

// ANAN fork build 340 (operator, 13.11: "a click anywhere outside the expanded
// frequency panel folds it and does nothing else, as we did for the
// panadapter's side buttons"). Same scheme as SpectrumOverlayMenu::
// closeSubPanelsOnOutsidePress (build 249): decided on the window-level press,
// before any widget sees it. Expanded = a tab (DSP / mode / RIT / DAX) or the
// meter selector is open. Presses in other top-level windows (a combo popup or
// a menu opened from the flag, dialogs) are theirs.
bool VfoWidget::foldOnOutsidePress(QObject* obj, QEvent* event)
{
    if (m_activeTab < 0 && !m_meterMenuOpen)
        return false;
    auto* win = qobject_cast<QWindow*>(obj);
    if (!win || !isVisible() || m_collapsed)
        return false;
    QWindow* top = win;
    while (top->parent())
        top = top->parent();
    const QWidget* hostTop = window();
    if (!hostTop || top != hostTop->windowHandle())
        return false;
    const QPoint global = static_cast<QMouseEvent*>(event)->globalPosition().toPoint();
    if (rect().contains(mapFromGlobal(global)))
        return false;   // inside the flag
    foldExpanded();
    // Build 393 (operator, 14.11: "the first click doing nothing else only on
    // the waterfall and panadapter, where it would retune; on a control the
    // flag folds AND the control acts -- the window buttons, the side
    // buttons, everything"). The plot is the SpectrumWidget itself; its
    // buttons, flags and menus are child widgets of their own.
    const QWidget* under = QApplication::widgetAt(global);
    return under && under->inherits("AetherSDR::SpectrumWidget");
}

bool VfoWidget::foldExpanded()
{
    if (m_activeTab < 0 && !m_meterMenuOpen)
        return false;
    if (m_meterMenuOpen)
        setMeterMenuOpen(false);
    if (m_activeTab >= 0) {
        closeActiveTab();
        relayoutToCurrentContent();
    }
    return true;
}

bool VfoWidget::eventFilter(QObject* obj, QEvent* event)
{
    // Build 872: the digit the wheel would turn, lit while the cursor is on it.
    if (obj == m_freqLabel && m_freqLabel) {
        switch (event->type()) {
        case QEvent::MouseMove: {
            const auto* me = static_cast<QMouseEvent*>(event);
            const int place = m_collapsed ? -1 : freqDigitPlaceAt(me->position().toPoint());
            if (place != m_hoverDigitPlace) {
                m_hoverDigitPlace = place;
                m_freqLabel->update();
            }
            break;
        }
        case QEvent::Leave:
        case QEvent::Hide:
            if (m_hoverDigitPlace >= 0) {
                m_hoverDigitPlace = -1;
                m_freqLabel->update();
            }
            break;
        case QEvent::Paint:
            // Under the text: painted first, QLabel's own paint follows.
            if (m_hoverDigitPlace >= 0) {
                const QRectF r = freqDigitRect(m_hoverDigitPlace);
                if (!r.isEmpty()) {
                    QPainter p(m_freqLabel);
                    p.setRenderHint(QPainter::Antialiasing, true);
                    p.setPen(Qt::NoPen);
                    p.setBrush(QColor(110, 180, 255, 80));
                    p.drawRoundedRect(r, 2.0, 2.0);
                }
            }
            break;
        default:
            break;
        }
    }

    if ((event->type() == QEvent::MouseButtonPress
         || event->type() == QEvent::MouseButtonDblClick)
        && foldOnOutsidePress(obj, event))
        return true;

    if (obj == m_fmRevBtn
        && (event->type() == QEvent::Hide
            || event->type() == QEvent::HideToParent
            || event->type() == QEvent::UngrabMouse
            || event->type() == QEvent::WindowDeactivate)) {
        releaseTransmitFrequencyCheck();
    }
    if (obj == m_freqEdit
        && (event->type() == QEvent::ShortcutOverride
            || event->type() == QEvent::KeyPress)) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if ((ke->key() == Qt::Key_Escape || ke->key() == Qt::Key_Cancel)
            && cancelDirectEntry()) {
            event->accept();
            return true;
        }
    }

    // Double-click on DIG offset label → switch to inline edit
    if (obj == m_digOffsetLabel && event->type() == QEvent::MouseButtonDblClick) {
        if (m_digOffsetStack && m_digOffsetEdit) {
            int cur = m_slice ? ((m_slice->mode() == "DIGL")
                ? m_slice->diglOffset() : m_slice->diguOffset()) : 0;
            m_digOffsetEdit->setText(QString::number(cur));
            m_digOffsetStack->setCurrentIndex(1);
            m_digOffsetEdit->selectAll();
            m_digOffsetEdit->setFocus();
        }
        return true;
    }

    // Double-click on frequency label → open inline edit
    if (obj == m_freqLabel && event->type() == QEvent::MouseButtonDblClick) {
        beginDirectEntry();
        return true;
    }
    // Right-click on frequency label → context menu (also handles the
    // collapsed-mode label, #4455). Double-click direct-entry is
    // deliberately not mirrored here: m_freqStack (which holds the edit
    // box) is hidden/mouse-transparent while collapsed and would need
    // real repositioning work to become usable — left as a follow-up.
    // Event type FIRST: comparing against the QPointer<QLabel> downcasts
    // through it, which is undefined for the collapsed label's own teardown
    // events once it is only a QWidget. A parent can destroy that sibling
    // before this VFO (e.g. after beginDirectEntry() raise()s us), so the
    // destructor's removeEventFilter() alone does not cover it (#6154).
    if (event->type() == QEvent::MouseButtonPress
        && (obj == m_freqLabel || obj == m_collapsedFreqLabel)) {
        auto* me = static_cast<QMouseEvent*>(event);
        if (me->button() == Qt::RightButton && m_slice) {
            ScopedChildWidget<QMenu> menuOwner(this);
            QMenu& menu = *menuOwner.get();
            AetherSDR::ThemeManager::instance().applyStyleSheet(&menu, "QMenu { background: {{color.background.0}}; color: {{color.text.primary}}; border: 1px solid #304060; }"
                "QMenu::item:selected { background: palette(highlight); color: palette(highlighted-text); }");
            const QPointer<SliceModel> slice(m_slice);
            menu.addAction("Add Spot", this, [this, slice] {
                if (!slice || m_slice != slice.data()) {
                    return;
                }
                emit addSpotRequested(slice->frequency());
            });
            menu.exec(me->globalPosition().toPoint());
            return true;
        }
    }

    return QWidget::eventFilter(obj, event);
}

// ── RADE status indicator ─────────────────────────────────────────────────

#ifdef HAVE_RADE
void VfoWidget::setRadeActive(bool on, const QString& label)
{
    m_radeLabel = label;
    m_radeActive = on;
    if (m_radeStatusLabel) {
        m_radeStatusLabel->setVisible(on);
        if (!on) {
            m_radeStatusLabel->setText("");
        }
    }
    updateSmartMtrValueText();   // build 545: the two share one place
    if (m_radeInfoRow) {
        // Build 341 (operator, 13.11): no row between the frequency and the
        // meter in FreeDV -- the SNR is written left of the frequency.
        m_radeInfoRow->setVisible(false);
        if (!on) {
            m_radeSnrLabel->setText("---");
            AetherSDR::ThemeManager::instance().applyStyleSheet(m_radeSnrLabel, "QLabel { color: {{color.text.secondary}}; font-size: 10px;"
                " background: transparent; border: none; padding: 0; margin: 0; }");
            m_radeOffsetLabel->hide();
            m_radeCallsignLabel->hide();
        }
    }
    m_fdvSynced = false;
    m_fdvSnrValid = false;
    m_fdvOffsValid = false;
    updateFdvBadge();   // build 341
    // Build 349: the Adaptive RX Filter group goes / comes back. Only when
    // its presence has to change (build 355).
    if (m_slice) {
        const bool ssb = m_slice->mode() == "USB" || m_slice->mode() == "LSB";
        if ((m_adaptive != nullptr) != (ssb && !on))
            rebuildFilterButtons();
    }
    // Build 340: FDV shows as the mode -- tab label and mode buttons.
    if (m_slice && m_tabBtns.size() > 2 && m_tabBtns[2])
        m_tabBtns[2]->setText(on ? QStringLiteral("FDV") : m_slice->mode());
    updateQuickModeButtons();
    // Build 338: the callsign strip under the flag.
    m_fdvTextOn = on;
    if (!on)
        m_fdvText.clear();
    relayoutToCurrentContent();
    syncFdvTextGeometry();
    // Build 355 (operator, 13.11: "choosing FDV the buttons are spaced too
    // far apart; back in SSB the two lower rows overlap and Adaptive RX is
    // half hidden under the flag's edge -- the flag has the wrong size").
    // The filter grid was rebuilt just above, and the relayout on the same
    // turn reads the tab page's size hint before the new grid has settled
    // (the reason updateModeTab defers its own, #3853): the flag kept the
    // height of the grid it had before. Sized again once the rebuilt grid is
    // laid out, and once more after the adaptive group has built itself.
    for (int ms : {0, 60}) {
        QTimer::singleShot(ms, this, [this] {
            relayoutToCurrentContent();
            syncFdvTextGeometry();
        });
    }
}

void VfoWidget::setRadeSynced(bool synced)
{
    if (!m_radeActive) return;
    m_fdvSynced = synced;
    if (!synced) {
        m_fdvSnrValid = false;
        m_fdvOffsValid = false;
    }
    updateFdvBadge();   // build 341
    if (!synced) {
        AetherSDR::ThemeManager::instance().applyStyleSheet(m_radeSnrLabel, "QLabel { color: {{color.text.secondary}}; font-size: 10px;"
            " background: transparent; border: none; padding: 0; margin: 0; }");
        m_radeSnrLabel->setText("---");
        m_radeOffsetLabel->hide();
    } else {
        // New sync acquired \u2014 clear callsign from previous transmission
        m_radeCallsignLabel->setText({});
        m_radeCallsignLabel->hide();
        m_fdvText.clear();   // build 338
        syncFdvTextGeometry();
    }
}

void VfoWidget::setRadeSnr(float snrDb)
{
    if (!m_radeActive || !m_radeSnrLabel) return;
    const QString color = (snrDb < 5.0f) ? "#e0e040" : "#00ff88";
    m_radeSnrLabel->setStyleSheet(
        QString("QLabel { color: %1; font-size: 10px;"
                " background: transparent; border: none; padding: 0; margin: 0; }")
            .arg(color));
    m_radeSnrLabel->setText(QString("%1dB").arg(static_cast<int>(snrDb)));
    m_fdvSnrDb = snrDb;
    m_fdvSnrValid = true;
    updateFdvBadge();   // build 341
}

// Build 341: the badge left of the frequency -- sync dot and "SNR: 12.3 dB"
// ("SNR: --.- dB" without sync).
void VfoWidget::updateFdvBadge()
{
    if (!m_radeStatusLabel)
        return;
    if (!m_radeActive) {
        m_radeStatusLabel->setText({});
        return;
    }
    const QString led = m_fdvSynced ? QStringLiteral("<font color='#00ff88'>\u25CF</font>")
                                    : QStringLiteral("<font color='#505050'>\u25CB</font>");
    const bool have = m_fdvSynced && m_fdvSnrValid;
    const QString color = !have ? QStringLiteral("#8090a0")
                        : (m_fdvSnrDb < 5.0f ? QStringLiteral("#e0e040") : QStringLiteral("#00ff88"));
    const QString val = have ? QString::number(static_cast<double>(m_fdvSnrDb), 'f', 1)
                             : QStringLiteral("--.-");
    QString text = QStringLiteral("%1 <font color='%2'>SNR: %3 dB</font>").arg(led, color, val);
    // Build 342 (operator, 13.11): second line, same font -- how far the
    // signal is from the tuning, as the modem measures it (RADE).
    if (m_fdvSynced && m_fdvOffsValid) {
        const int hz = static_cast<int>(std::lround(m_fdvOffsHz));
        text += QStringLiteral("<br><font color='#0a0a14'>\u25CF</font> "
                               "<font color='#8090a0'>Offset: %1%2 Hz</font>")
                    .arg(hz >= 0 ? QStringLiteral("+") : QString()).arg(hz);
    }
    if (m_radeStatusLabel->text() != text)
        m_radeStatusLabel->setText(text);
    m_radeStatusLabel->setToolTip(m_radeLabel);
}

void VfoWidget::setRadeFreqOffset(float hz)
{
    if (!m_radeActive || !m_radeOffsetLabel) return;
    const QString sign = (hz >= 0) ? "+" : "";
    m_radeOffsetLabel->setText(QString("%1%2Hz").arg(sign).arg(static_cast<int>(hz)));
    m_radeOffsetLabel->show();
    m_fdvOffsHz = hz;
    m_fdvOffsValid = true;
    updateFdvBadge();   // build 342
}

void VfoWidget::setRadeCallsign(const QString& callsign)
{
    // Build 338: shown in the strip under the flag, not in the info row.
    m_fdvText = callsign.left(8);
    syncFdvTextGeometry();
    if (!m_radeCallsignLabel) return;
    m_radeCallsignLabel->setText({});
    m_radeCallsignLabel->hide();
}
#endif

bool VfoWidget::flagCovers(const QRect& area) const
{
    if (!isHidden() && geometry().intersects(area))
        return true;
    const QWidget* parent = parentWidget();
    // The shadow is not counted: it is not the flag.
    const std::initializer_list<QWidget*> satellites = {
        m_closeSliceBtn.data(), m_lockVfoBtn.data(),
        m_recordBtn.data(), m_playBtn.data(),
        m_collapsedFreqLabel.data(), m_collapsedValueLabel.data(),
        m_fdvTextLabel.data(),
    };
    for (const QWidget* sat : satellites) {
        if (sat && !sat->isHidden() && sat->parentWidget() == parent
            && sat->geometry().intersects(area))
            return true;
    }
    return false;
}

QRect VfoWidget::footprint() const
{
    QRect r = isHidden() ? QRect() : geometry();
    const QWidget* parent = parentWidget();
    const std::initializer_list<QWidget*> satellites = {
        m_closeSliceBtn.data(), m_lockVfoBtn.data(),
        m_recordBtn.data(), m_playBtn.data(),
        m_collapsedFreqLabel.data(), m_collapsedValueLabel.data(),
        m_fdvTextLabel.data(),
    };
    for (const QWidget* sat : satellites) {
        if (sat && !sat->isHidden() && sat->parentWidget() == parent)
            r |= sat->geometry();
    }
    return r;
}

// ANAN fork build 864: the flag in an applet window ("Detach Flag to Applet").
void VfoWidget::setAppletMode(bool on)
{
    m_appletMode = on;
    if (on && m_collapsed)
        setCollapsed(false, /*persist=*/false);
    placeForApplet();
}

void VfoWidget::placeForApplet()
{
    if (!m_appletMode)
        return;
    m_lastOnLeft = false;
    if (pos() != QPoint(0, 0))
        move(0, 0);
    // The buttons the panadapter puts beside the flag: at its right, stacked.
    constexpr int kBtn = 20;
    constexpr int kGap = 2;
    const int x = width() + kGap;
    int y = 0;
    for (QWidget* b : {static_cast<QWidget*>(m_closeSliceBtn.data()),
                       static_cast<QWidget*>(m_lockVfoBtn.data()),
                       static_cast<QWidget*>(m_recordBtn.data()),
                       static_cast<QWidget*>(m_playBtn.data())}) {
        if (!b)
            continue;
        b->move(x, y);
        b->raise();
        y += kBtn + kGap;
    }
    if (m_collapsedFreqLabel)
        m_collapsedFreqLabel->hide();
    syncShadowGeometry();
    syncFdvTextGeometry();
}

void VfoWidget::setSuppressed(bool on)
{
    if (m_suppressed == on)
        return;
    m_suppressed = on;
    const std::initializer_list<QWidget*> buttons = {
        m_closeSliceBtn.data(), m_lockVfoBtn.data(), m_recordBtn.data(), m_playBtn.data(),
    };
    if (on) {
        hide();
        for (QWidget* b : buttons)
            if (b)
                b->hide();
        if (m_collapsedFreqLabel)
            m_collapsedFreqLabel->hide();
        if (m_collapsedValueLabel)
            m_collapsedValueLabel->hide();
        if (m_shadowWidget)
            m_shadowWidget->hide();
        if (m_fdvTextLabel)
            m_fdvTextLabel->hide();
    } else {
        show();
        raise();
        if (m_collapsed) {
            if (m_collapsedFreqLabel)
                m_collapsedFreqLabel->show();
            updateSmartMtrValueText();
        } else {
            for (QWidget* b : buttons)
                if (b)
                    b->show();
        }
        syncShadowGeometry();
        syncFdvTextGeometry();
        // Build 897 (operator, 29.11: "after the applet closes the flag comes
        // back undrawn -- close, lock, record are there, nothing else"): its
        // layout again for what it shows now, and a report of what that is.
        if (!m_collapsed)
            relayoutToCurrentContent();
        int shownKids = 0, kids = 0;
        for (QWidget* c : findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
            ++kids;
            if (!c->isHidden())
                ++shownKids;
        }
        qInfo().nospace() << "ANAN flag back on the panadapter: slice "
                          << (m_slice ? m_slice->sliceId() : -1) << ", collapsed " << m_collapsed
                          << ", geometry " << geometry() << ", children shown " << shownKids << "/" << kids
                          << ", hidden-before-collapse " << m_hiddenBeforeCollapse.size();
    }
    // The spectrum places (or stops placing) the flag on its next pass.
    if (QWidget* p = parentWidget())
        p->update();
}

void VfoWidget::reparentFlagSatellites(QWidget* newParent)
{
    if (!newParent) {
        return;
    }
    const std::initializer_list<QWidget*> satellites = {
        m_closeSliceBtn.data(), m_lockVfoBtn.data(),
        m_recordBtn.data(), m_playBtn.data(),
        m_collapsedFreqLabel.data(), m_collapsedValueLabel.data(),
        m_shadowWidget.data(),
        m_fdvTextLabel.data(),   // build 338
    };
    for (QWidget* sat : satellites) {
        if (!sat || sat->parentWidget() == newParent) {
            continue;
        }
        // setParent() hides the widget; restore its prior visibility so a
        // shown button doesn't vanish until the next collapse toggle. The
        // next updatePosition() re-places it in the new coordinate space.
        const bool wasVisible = sat->isVisible();
        sat->setParent(newParent);
        sat->setVisible(wasVisible);
        sat->raise();
    }
    syncShadowGeometry();
}

} // namespace AetherSDR
