#include "DivApplet.h"
#include "ButtonStyles.h"

#include "ComboStyle.h"
#include "GuardedSlider.h"
#include "PersistentDialog.h"   // build 1195
#include "Theme.h"
#include "core/ThemeManager.h"
#include "core/backends/anan/AnanDiversity.h"

#include <QButtonGroup>
#include <QComboBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QFont>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>

namespace AetherSDR {

namespace {

constexpr int kLabelW = 48;
constexpr int kHistoryLen = 300;   // 60 s at 5 Hz

QLabel* rowLabel(const QString& text)
{
    auto* l = new QLabel(text);
    ThemeManager::instance().applyStyleSheet(
        l, "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
    l->setFixedWidth(kLabelW);
    return l;
}

// ANAN fork build 1199 (operator, 28.12: "centre the Hear and Ref buttons
// between the end of the label on the left and the applet's border on the
// right"): a row label as wide as its text, so the buttons after it have the
// same gap on both sides (the row's spacing on the left, the applet's margin,
// also 4 px, on the right).
QLabel* textRowLabel(const QString& text)
{
    auto* l = new QLabel(text);
    ThemeManager::instance().applyStyleSheet(
        l, "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
    l->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    return l;
}

QLabel* sectionLabel(const QString& text)
{
    auto* l = new QLabel(text);
    ThemeManager::instance().applyStyleSheet(
        l, "QLabel { color: {{color.text.primary}}; font-size: 11px; font-weight: bold; }");
    return l;
}

QLabel* valueLabel(int width)
{
    auto* l = new QLabel;
    l->setFixedWidth(width);
    l->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    ThemeManager::instance().applyStyleSheet(
        l, "QLabel { color: {{color.text.primary}}; font-size: 11px; }");
    return l;
}

QPushButton* button(const QString& text, bool checkable, const char* styleId = "ps.button")
{
    auto* b = new QPushButton(text);
    b->setCheckable(checkable);
    b->setFixedHeight(22);
    // ANAN fork build 1186: a button that is checked but disabled (Main /
    // Aux / Mix with DIV off, Hold / Combine with AUTO off) keeps the plain
    // background instead of the blue (green) "selected" one.
    const QString offRule = ButtonStyles::themedEnabled()
        ? QStringLiteral("QPushButton:checked:disabled { background: {{color.button.ps.background}}; "
                         "border: 1px solid {{color.button.ps.border}}; "
                         "color: {{color.button.ps.disabled.text}}; }")
        : QStringLiteral("QPushButton:checked:disabled { background: #1a2a3a; "
                         "border: 1px solid #304050; color: #607080; }");
    ThemeManager::instance().applyStyleSheet(b, ButtonStyles::sheet(styleId) + offRule);
    return b;
}

QDoubleSpinBox* spin(double lo, double hi, double step, int decimals, const QString& suffix)
{
    auto* s = new QDoubleSpinBox;
    s->setRange(lo, hi);
    s->setSingleStep(step);
    s->setDecimals(decimals);
    s->setSuffix(suffix);
    s->setFixedHeight(20);
    ThemeManager::instance().applyStyleSheet(
        s, "QDoubleSpinBox { color: {{color.text.primary}}; font-size: 11px; }");
    return s;
}

void setLamp(QLabel* l, const QString& bg, const QString& fg = QStringLiteral("#0b0e12"))
{
    // ANAN fork build 1194: the style only when its colours change -- a new
    // style sheet each refresh (5 a second) re-polished the label and laid
    // the panel out again.
    const QString key = bg + fg;
    if (l->property("divLampKey").toString() == key)
        return;
    l->setProperty("divLampKey", key);
    l->setStyleSheet(QStringLiteral("QLabel { background: %1; color: %2; border: 1px solid #304050;"
                                    " border-radius: 2px; font-size: 10px; font-weight: bold; }")
                         .arg(bg, fg));
}

QString db1(double v)
{
    return QString::number(v, 'f', 1) + QStringLiteral(" dB");
}

} // namespace

// ── The multiplier on the complex plane ────────────────────────────────────
// The auxiliary stream's gain and phase: the unit circle is a gain of 1
// (0 dB), the left point (-1) is the "same noise on both antennas" null. A
// trail of the last seconds shows how steady the estimate is.
class DivPolarPlot : public QWidget {
public:
    explicit DivPolarPlot(QWidget* parent = nullptr) : QWidget(parent)
    {
        setMinimumSize(300, 300);   // build 1197: twice the ring (was 150)
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }
    // ANAN fork build 1197 (operator, 28.12: "in manual mode it would be handy
    // to set the phase and the amplitude by a point on the circle"): with AUTO
    // off, a press or a drag of the left button puts the manual multiplier
    // there -- its distance from the centre is the gain, its angle the phase.
    // The scale is held while dragging (it follows the points otherwise).
    std::function<void(double re, double im)> onManual;
    void setEditable(bool on)
    {
        m_editable = on;
        if (!on)
            m_dragging = false;
        setCursor(on ? Qt::CrossCursor : Qt::ArrowCursor);
        setToolTip(on ? QStringLiteral("Click or drag: the manual gain (distance from the centre;\n"
                                       "the dashed ring is 0 dB) and phase (angle)")
                      : QString());
    }
    void push(double re, double im, bool live)
    {
        m_points.emplace_back(re, im);
        while (m_points.size() > 80)
            m_points.pop_front();
        m_live = live;
        update();
    }
    void setManual(double re, double im)
    {
        m_manRe = re;
        m_manIm = im;
        update();
    }

protected:
    void mousePressEvent(QMouseEvent* e) override
    {
        if (!m_editable || e->button() != Qt::LeftButton) {
            QWidget::mousePressEvent(e);
            return;
        }
        m_dragging = true;
        m_dragScale = m_lastScale;
        pick(e->position());
    }
    void mouseMoveEvent(QMouseEvent* e) override
    {
        if (m_dragging && (e->buttons() & Qt::LeftButton))
            pick(e->position());
        else
            QWidget::mouseMoveEvent(e);
    }
    void mouseReleaseEvent(QMouseEvent* e) override
    {
        if (m_dragging && e->button() == Qt::LeftButton) {
            m_dragging = false;
            update();
        } else {
            QWidget::mouseReleaseEvent(e);
        }
    }
    void pick(const QPointF& pos)
    {
        if (m_dragScale <= 0.0)
            return;
        const QPointF c(width() / 2.0, height() / 2.0);
        const double re = (pos.x() - c.x()) / m_dragScale;
        const double im = (c.y() - pos.y()) / m_dragScale;
        m_manRe = re;
        m_manIm = im;
        update();
        if (onManual)
            onManual(re, im);
    }
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(rect(), QColor(0x0b, 0x0e, 0x12));
        const double side = std::min(width(), height()) - 8.0;
        const QPointF c(width() / 2.0, height() / 2.0);
        double maxMag = 1.25;
        for (const auto& pt : m_points)
            maxMag = std::max(maxMag, std::hypot(pt.first, pt.second) * 1.1);
        maxMag = std::max(maxMag, std::hypot(m_manRe, m_manIm) * 1.1);
        // Build 1197: the scale held while the manual point is dragged.
        const double scale = m_dragging && m_dragScale > 0.0 ? m_dragScale : side / 2.0 / maxMag;
        m_lastScale = scale;
        const auto at = [&](double re, double im) { return QPointF(c.x() + re * scale, c.y() - im * scale); };
        p.setPen(QPen(QColor(0x30, 0x40, 0x50), 1));
        p.drawLine(QPointF(c.x() - side / 2, c.y()), QPointF(c.x() + side / 2, c.y()));
        p.drawLine(QPointF(c.x(), c.y() - side / 2), QPointF(c.x(), c.y() + side / 2));
        p.setPen(QPen(QColor(0x50, 0x70, 0x90), 1, Qt::DashLine));
        p.drawEllipse(c, scale, scale);   // |w| = 1, 0 dB
        p.setPen(QColor(0x80, 0x90, 0xa0));
        QFont f = p.font();
        f.setPixelSize(9);
        p.setFont(f);
        p.drawText(at(1.0, 0.0) + QPointF(2, -2), QStringLiteral("0 dB"));
        p.drawText(QPointF(4, 12), QStringLiteral("aux multiplier"));
        // Trail
        for (std::size_t i = 0; i < m_points.size(); ++i) {
            const double a = 0.15 + 0.85 * double(i + 1) / double(m_points.size());
            QColor col(0x30, 0xc0, 0x60);
            col.setAlphaF(a);
            p.setPen(Qt::NoPen);
            p.setBrush(col);
            p.drawEllipse(at(m_points[i].first, m_points[i].second), 2.0, 2.0);
        }
        if (!m_points.empty()) {
            p.setBrush(m_live ? QColor(0x40, 0xff, 0x80) : QColor(0x80, 0x90, 0xa0));
            p.setPen(QPen(Qt::white, 1));
            p.drawEllipse(at(m_points.back().first, m_points.back().second), 4.0, 4.0);
        }
        // The manual setting
        p.setBrush(Qt::NoBrush);
        const QPointF m = at(m_manRe, m_manIm);
        // ANAN fork build 1202 (operator, 28.12): a ray from the centre to the
        // manual point -- its length the gain, its angle the phase.
        {
            QColor ray(0xff, 0xb0, 0x30);
            ray.setAlpha(m_editable ? 200 : 110);
            p.setPen(QPen(ray, 1.2));
            p.drawLine(c, m);
        }
        p.setPen(QPen(QColor(0xff, 0xb0, 0x30), 1.5));
        p.drawLine(m + QPointF(-5, 0), m + QPointF(5, 0));
        p.drawLine(m + QPointF(0, -5), m + QPointF(0, 5));
    }

private:
    std::deque<std::pair<double, double>> m_points;
    double m_manRe = -1.0, m_manIm = 0.0;
    bool m_live = false;
    bool m_editable = false;      // build 1197
    bool m_dragging = false;
    double m_dragScale = 0.0;
    double m_lastScale = 0.0;
};

// ── The history of the null ─────────────────────────────────────────────────
// Green: the change of the passband's power with the multiplier applied
// (WDSP info[4], what the operator hears); blue: the depth of the estimate
// (info[2]); yellow: the coherence (info[1], 0 .. 1 on the right scale).
class DivHistoryPlot : public QWidget {
public:
    explicit DivHistoryPlot(QWidget* parent = nullptr) : QWidget(parent)
    {
        setMinimumHeight(90);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    }
    void push(double passbandDb, double depthDb, double coherence)
    {
        m_pb.push_back(passbandDb);
        m_depth.push_back(depthDb);
        m_coh.push_back(coherence);
        while (m_pb.size() > static_cast<std::size_t>(kHistoryLen)) {
            m_pb.pop_front();
            m_depth.pop_front();
            m_coh.pop_front();
        }
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(rect(), QColor(0x0b, 0x0e, 0x12));
        const QRectF r = QRectF(rect()).adjusted(26, 4, -18, -4);
        constexpr double top = 10.0, bottom = -60.0;   // dB
        const auto y = [&](double db) {
            return r.top() + (top - std::clamp(db, bottom, top)) / (top - bottom) * r.height();
        };
        QFont f = p.font();
        f.setPixelSize(9);
        p.setFont(f);
        for (double db = 0.0; db >= bottom; db -= 20.0) {
            p.setPen(QPen(QColor(0x30, 0x40, 0x50), 1, db == 0.0 ? Qt::SolidLine : Qt::DotLine));
            p.drawLine(QPointF(r.left(), y(db)), QPointF(r.right(), y(db)));
            p.setPen(QColor(0x80, 0x90, 0xa0));
            p.drawText(QPointF(2, y(db) + 3), QString::number(int(db)));
        }
        p.drawText(QPointF(r.right() + 3, r.top() + 8), QStringLiteral("1"));
        p.drawText(QPointF(r.right() + 3, r.bottom()), QStringLiteral("0"));
        const auto draw = [&](const std::deque<double>& v, const QColor& col, bool unit) {
            if (v.size() < 2)
                return;
            QPainterPath path;
            for (std::size_t i = 0; i < v.size(); ++i) {
                const double x = r.right() - double(v.size() - 1 - i) / double(kHistoryLen - 1) * r.width();
                const double yy = unit ? r.bottom() - std::clamp(v[i], 0.0, 1.0) * r.height() : y(v[i]);
                if (i == 0)
                    path.moveTo(x, yy);
                else
                    path.lineTo(x, yy);
            }
            p.setPen(QPen(col, 1.3));
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
        };
        draw(m_coh, QColor(0xe0, 0xc0, 0x40), true);
        draw(m_depth, QColor(0x40, 0x90, 0xff), false);
        draw(m_pb, QColor(0x40, 0xe0, 0x70), false);
        p.setPen(QColor(0x40, 0xe0, 0x70));
        p.drawText(QPointF(r.left() + 4, r.bottom() - 4), QStringLiteral("passband"));
        p.setPen(QColor(0x40, 0x90, 0xff));
        p.drawText(QPointF(r.left() + 56, r.bottom() - 4), QStringLiteral("depth"));
        p.setPen(QColor(0xe0, 0xc0, 0x40));
        p.drawText(QPointF(r.left() + 92, r.bottom() - 4), QStringLiteral("coherence"));
    }

private:
    std::deque<double> m_pb, m_depth, m_coh;
};

// ── The applet ──────────────────────────────────────────────────────────────

DivApplet::DivApplet(QWidget* parent)
    : QWidget(parent)
{
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(4, 2, 4, 4);
    vbox->setSpacing(3);

    // ── Docked: on / auto / mode / acquire ─────────────────────────────
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        m_divBtn = button(tr("DIV"), true, "ps.ps");
        m_divBtn->setMinimumWidth(40);
        m_divBtn->setToolTip(tr("Diversity on / off: receiver A (RX1) from the mix of the radio's two ADCs\n"
                                "(ADC1: RX1's antennas, ADC2: the RX2 input), both on RX1's frequency"));
        row->addWidget(m_divBtn);
        m_autoBtn = button(tr("AUTO"), true);
        m_autoBtn->setToolTip(tr("Automatic nulling (WDSP adaptive null estimator): it finds the\n"
                                 "auxiliary antenna's gain and phase itself and keeps them current.\n"
                                 "Off: the gain and phase below, set by hand"));
        row->addWidget(m_autoBtn);
        m_mode = new QComboBox;
        m_mode->addItem(tr("Wideband"));
        m_mode->addItem(tr("Passband"));
        // ANAN fork build 1205 (operator, 28.12): WDSP 2.2.0's passband mode
        // with NNR -- a network keeps the wanted signal out of the estimate.
        m_mode->addItem(tr("Passband Auto"));
        applyComboStyle(m_mode);
        m_mode->setToolTip(tr("Wideband: local noise heard across the spectrum (switching supplies,\n"
                              "power lines) -- found beside the passband, nothing to press.\n"
                              "Passband: interference only in the passband (an inverter's warble) --\n"
                              "press Acquire between overs, while it is heard and the station is not.\n"
                              "Passband Auto: the same interference, found by itself -- a neural network\n"
                              "(NNR, voice or CW model by the mode) keeps the station out of the estimate.\n"
                              "Not in the digital modes: Wideband runs there instead"));
        row->addWidget(m_mode, 1);
        m_acquireBtn = button(tr("Acquire"), false);
        m_acquireBtn->setToolTip(tr("Passband mode: show the estimator the interference -- press while it\n"
                                    "is there and the wanted station is not (between overs).\n"
                                    "Passband Auto: starts its search afresh (seldom needed)"));
        row->addWidget(m_acquireBtn);
        vbox->addLayout(row);
    }
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        m_stateLamp = new QLabel(tr("OFF"));
        m_stateLamp->setAlignment(Qt::AlignCenter);
        m_stateLamp->setFixedHeight(18);
        // ANAN fork build 1194 (operator, 28.12: "pressing DIV in the docked
        // applet, the whole applet panel jerks sideways for a while"): the lamp
        // and the state line asked for the width of their text, so each new
        // text (5 a second: "Searching 3 / 12", "Nulling -23.4 dB") widened or
        // narrowed the panel. The lamp is as wide as its longest word, the line
        // takes the width it is given and cuts its text there (all of it in
        // the tooltip).
        {
            QFont lf = m_stateLamp->font();
            lf.setPixelSize(10);
            lf.setBold(true);
            const QFontMetrics lfm(lf);
            int w = 64;
            for (const QString& t : {tr("OFF"), tr("N/A"), tr("WAIT"), tr("MANUAL"), tr("ACQUIRE"),
                                     tr("START"), tr("NULLING"), tr("NO NOISE"), tr("HELD"),
                                     tr("ACQUIRE?"), tr("HOLDING")})
                w = std::max(w, lfm.horizontalAdvance(t) + 12);
            m_stateLamp->setFixedWidth(w);
        }
        setLamp(m_stateLamp, QStringLiteral("#1a2a3a"), QStringLiteral("#8090a0"));
        row->addWidget(m_stateLamp);
        m_stateText = new QLabel;
        ThemeManager::instance().applyStyleSheet(
            m_stateText, "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
        m_stateText->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        m_stateText->setMinimumWidth(1);
        row->addWidget(m_stateText, 1);
        vbox->addLayout(row);
    }
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        row->addWidget(rowLabel(tr("Gain:")));
        m_gain = new GuardedSlider(Qt::Horizontal);
        m_gain->setRange(-80, 40);   // half dB
        applyPrimarySliderStyle(m_gain);
        m_gain->setToolTip(tr("The auxiliary antenna's gain, -40 .. +20 dB (by hand, AUTO off;\n"
                              "with AUTO on it shows the estimator's)"));
        row->addWidget(m_gain, 1);
        m_gainValue = valueLabel(56);
        row->addWidget(m_gainValue);
        vbox->addLayout(row);
    }
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        row->addWidget(rowLabel(tr("Phase:")));
        m_phase = new GuardedSlider(Qt::Horizontal);
        m_phase->setRange(-180, 180);
        applyPrimarySliderStyle(m_phase);
        m_phase->setToolTip(tr("The auxiliary antenna's phase, -180 .. 180 degrees (by hand, AUTO off;\n"
                               "with AUTO on it shows the estimator's)"));
        row->addWidget(m_phase, 1);
        m_phaseValue = valueLabel(56);
        row->addWidget(m_phaseValue);
        vbox->addLayout(row);
    }
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        row->addWidget(textRowLabel(tr("Hear:")));   // build 1199
        m_outRef = button(tr("Main"), true);
        m_outRef->setToolTip(tr("The reference antenna alone"));
        m_outAux = button(tr("Aux"), true);
        m_outAux->setToolTip(tr("The auxiliary antenna alone"));
        m_outMix = button(tr("Mix"), true);
        m_outMix->setToolTip(tr("The two mixed: the null is heard only here"));
        auto* group = new QButtonGroup(this);
        group->setExclusive(true);
        group->addButton(m_outRef, 0);
        group->addButton(m_outAux, 1);
        group->addButton(m_outMix, 2);
        row->addWidget(m_outRef, 1);
        row->addWidget(m_outAux, 1);
        row->addWidget(m_outMix, 1);
        vbox->addLayout(row);
        connect(group, &QButtonGroup::idClicked, this, [this](int) {
            if (!m_loading)
                pushSettings();
        });
    }
    {
        // ANAN fork build 1197 (operator, 28.12): the reference ADC here (it was
        // in the Div View window), "ADC1" / "ADC2", beside the window's button
        // (moved from the Hear row, whose buttons take the width again).
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        row->addWidget(textRowLabel(tr("Ref:")));    // build 1199
        m_refAdc = new QComboBox;
        m_refAdc->addItem(tr("ADC1"));
        m_refAdc->addItem(tr("ADC2"));
        applyComboStyle(m_refAdc);
        m_refAdc->setToolTip(tr("The reference antenna -- the one kept as it is; the other one's gain\n"
                                "and phase are set against it. ADC1: RX1's antennas; ADC2: the RX2 input.\n"
                                "The best auxiliary antenna hears the local noise at least as strongly as\n"
                                "the main one, distant stations weakly"));
        row->addWidget(m_refAdc, 1);
        row->addSpacing(4);   // build 1200 (operator): a gap between the list and the button (12 px)
        // Build 1195: the Diversity window (as PS's Amp View...).
        m_viewBtn = button(tr("Div View..."), false);
        m_viewBtn->setToolTip(tr("The Diversity window: the estimator's settings, the multiplier on a\n"
                                 "polar plot, the history of the null and every reading"));
        row->addWidget(m_viewBtn, 1);
        vbox->addLayout(row);
    }
    m_reason = new QLabel;
    m_reason->setWordWrap(true);
    ThemeManager::instance().applyStyleSheet(
        m_reason, "QLabel { color: #e0a040; font-size: 10px; }");
    m_reason->setVisible(false);
    vbox->addWidget(m_reason);

    // ── Popped out: settings, graphs, readings ──────────────────────────
    m_large = new QWidget;
    {
        auto* lv = new QVBoxLayout(m_large);
        lv->setContentsMargins(0, 4, 0, 0);
        lv->setSpacing(3);
        lv->addWidget(sectionLabel(tr("Estimator")));   // (build 1197: Ref in the applet)
        {
            auto* row = new QHBoxLayout;
            row->setSpacing(4);
            m_holdBtn = button(tr("Hold"), true);
            m_holdBtn->setToolTip(tr("Freeze the multiplier in force; the estimate goes on"));
            m_combineBtn = button(tr("Combine"), true);
            m_combineBtn->setToolTip(tr("Also use the second antenna against fading: the wanted station's\n"
                                        "signal of both antennas combined (WDSP, experimental)"));
            m_copyBtn = button(tr("To Manual"), false);
            m_copyBtn->setToolTip(tr("Copy the estimator's gain and phase to the manual controls and\n"
                                     "switch AUTO off -- keep the null and adjust it by hand"));
            m_restartBtn = button(tr("Restart"), false);
            m_restartBtn->setToolTip(tr("Start the estimator's averaging over"));
            row->addWidget(m_holdBtn, 1);
            row->addWidget(m_combineBtn, 1);
            row->addWidget(m_copyBtn, 1);
            row->addWidget(m_restartBtn, 1);
            lv->addLayout(row);
        }
        {
            auto* grid = new QGridLayout;
            grid->setHorizontalSpacing(4);
            grid->setVerticalSpacing(2);
            m_tau = spin(0.064, 5.0, 0.05, 3, tr(" s"));
            m_tau->setToolTip(tr("Time-constant of the averaging (default 0.2 s): longer is steadier,\n"
                                 "shorter follows faster"));
            m_threshold = spin(0.0, 1.0, 0.05, 2, QString());
            m_threshold->setToolTip(tr("Coherence below which no multiplier is applied (default 0.25)"));
            m_guard = spin(0.0, 20000.0, 100.0, 0, tr(" Hz"));
            m_guard->setToolTip(tr("Wideband mode: the distance beyond each passband edge not used (default 1500 Hz)"));
            m_halfWidth = spin(2000.0, 400000.0, 1000.0, 0, tr(" Hz"));
            m_halfWidth->setToolTip(tr("Wideband mode: from the passband's centre to each outer edge of the\n"
                                       "band the estimate is taken from (default 60000 Hz; at most 0.45 x rate)"));
            grid->addWidget(rowLabel(tr("Tau:")), 0, 0);
            grid->addWidget(m_tau, 0, 1);
            grid->addWidget(rowLabel(tr("Thresh:")), 0, 2);
            grid->addWidget(m_threshold, 0, 3);
            grid->addWidget(rowLabel(tr("Guard:")), 1, 0);
            grid->addWidget(m_guard, 1, 1);
            grid->addWidget(rowLabel(tr("Width:")), 1, 2);
            grid->addWidget(m_halfWidth, 1, 3);
            lv->addLayout(grid);
        }
        lv->addWidget(sectionLabel(tr("Null")));
        {
            auto* row = new QHBoxLayout;
            row->setSpacing(4);
            m_polar = new DivPolarPlot;
            row->addWidget(m_polar, 1);
            lv->addLayout(row);
        }
        m_history = new DivHistoryPlot;
        lv->addWidget(m_history);
        lv->addWidget(sectionLabel(tr("Readings")));
        m_infoGrid = new QGridLayout;
        m_infoGrid->setHorizontalSpacing(6);
        m_infoGrid->setVerticalSpacing(1);
        static const char* kNames[24] = {
            "RX1 from", "Rate", "State", "Coherence", "Depth", "Reduction",
            "Passband", "Inliers", "Delay", "Frames", "Skipped", "Sync events",
            "Magnitude", "Phase", "Restarts", "FFT / bin", "Last jump", "Main level",
            "Aux level", "Out level", "Combining", "SNR main / aux", "SNR base / comb", "Search"};
        for (int i = 0; i < 24; ++i) {
            auto* name = new QLabel(QString::fromLatin1(kNames[i]) + QLatin1Char(':'));
            ThemeManager::instance().applyStyleSheet(
                name, "QLabel { color: {{color.text.secondary}}; font-size: 10px; }");
            m_info[i] = new QLabel(QStringLiteral("--"));
            ThemeManager::instance().applyStyleSheet(
                m_info[i], "QLabel { color: {{color.text.primary}}; font-size: 10px; }");
            const int r = i / 2, c = (i % 2) * 2;
            m_infoGrid->addWidget(name, r, c);
            m_infoGrid->addWidget(m_info[i], r, c + 1);
        }
        m_infoGrid->setColumnStretch(1, 1);
        m_infoGrid->setColumnStretch(3, 1);
        lv->addLayout(m_infoGrid);
    }
    // Build 1195: the page in its own window, opened by "Div View..." (kept
    // when closed -- the page's controls are the applet's).
    m_view = new PersistentDialog(tr("Diversity - Div View"), QStringLiteral("DivViewGeometry"), this);
    {
        auto* vl = new QVBoxLayout(m_view->bodyWidget());
        vl->setContentsMargins(0, 0, 0, 0);
        vl->addWidget(m_large, 1);
    }
    m_view->setMinimumWidth(440);
    // Build 1197: a point put on the circle sets the manual gain and phase
    // (the sliders, so the applet shows them and they are saved as before).
    m_polar->onManual = [this](double re, double im) {
        if (m_autoBtn->isChecked() || !m_divBtn->isChecked())
            return;
        const double mag = std::hypot(re, im);
        const double gdb = mag > 0.0 ? 20.0 * std::log10(mag) : -40.0;
        const int g = static_cast<int>(std::lround(std::clamp(gdb, -40.0, 20.0) * 2.0));
        const int ph = static_cast<int>(std::lround(std::atan2(im, re) * 180.0 / std::numbers::pi));
        m_loading = true;
        {
            const QSignalBlocker b1(m_gain), b2(m_phase);
            m_gain->setValue(g);
            m_phase->setValue(std::clamp(ph, -180, 180));
        }
        m_loading = false;
        pushSettings();
    };
    connect(m_viewBtn, &QPushButton::clicked, this, [this] {
        m_view->show();
        m_view->raise();
        m_view->activateWindow();
        refresh();
    });

    // ── Wiring ──────────────────────────────────────────────────────────
    const auto changed = [this] {
        if (!m_loading)
            pushSettings();
    };
    connect(m_divBtn, &QPushButton::toggled, this, changed);
    connect(m_autoBtn, &QPushButton::toggled, this, changed);
    connect(m_mode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, changed);
    connect(m_refAdc, QOverload<int>::of(&QComboBox::currentIndexChanged), this, changed);
    connect(m_holdBtn, &QPushButton::toggled, this, changed);
    connect(m_combineBtn, &QPushButton::toggled, this, changed);
    connect(m_gain, &QSlider::valueChanged, this, changed);
    connect(m_phase, &QSlider::valueChanged, this, changed);
    for (QDoubleSpinBox* s : {m_tau, m_threshold, m_guard, m_halfWidth})
        connect(s, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, changed);
    connect(m_acquireBtn, &QPushButton::clicked, this, [] {
        auto& d = anan::AnanDiversity::instance();
        anan::AnanDivSettings s = d.settings();
        ++s.acquireCount;
        d.setSettings(s);
    });
    connect(m_restartBtn, &QPushButton::clicked, this, [] {
        auto& d = anan::AnanDiversity::instance();
        anan::AnanDivSettings s = d.settings();
        ++s.restartCount;
        d.setSettings(s);
    });
    connect(m_copyBtn, &QPushButton::clicked, this, [this] {
        // WDSP Guide 8.7.5: the estimator's multipliers to the manual controls.
        m_loading = true;
        {
            const QSignalBlocker b1(m_autoBtn), b2(m_gain), b3(m_phase);
            m_autoBtn->setChecked(false);
            const double gdb = m_lastMag > 0.0 ? 20.0 * std::log10(m_lastMag) : -40.0;
            m_gain->setValue(static_cast<int>(std::lround(std::clamp(gdb, -40.0, 20.0) * 2.0)));
            m_phase->setValue(static_cast<int>(std::lround(m_lastPhaseDeg)));
        }
        m_loading = false;
        pushSettings();
    });

    m_saveTimer = new QTimer(this);
    m_saveTimer->setSingleShot(true);
    m_saveTimer->setInterval(1000);
    connect(m_saveTimer, &QTimer::timeout, this, [] { anan::AnanDiversity::instance().persist(); });

    m_timer = new QTimer(this);
    m_timer->setInterval(200);
    connect(m_timer, &QTimer::timeout, this, &DivApplet::refresh);
    m_timer->start();

    loadControls();
    refresh();
}

void DivApplet::setFloating(bool on)
{
    // Build 1195: the page is in the Div View window now; popped out, the
    // applet stays as docked.
    m_floating = on;
}

void DivApplet::loadControls()
{
    const anan::AnanDivSettings s = anan::AnanDiversity::instance().settings();
    m_loading = true;
    m_divBtn->setChecked(s.enabled);
    m_autoBtn->setChecked(s.autoOn);
    m_mode->setCurrentIndex(s.mode);
    m_refAdc->setCurrentIndex(s.refAdc);
    m_holdBtn->setChecked(s.hold);
    m_combineBtn->setChecked(s.combine);
    m_gain->setValue(static_cast<int>(std::lround(s.gainDb * 2.0)));
    m_phase->setValue(static_cast<int>(std::lround(s.phaseDeg)));
    m_outRef->setChecked(s.output == 0);
    m_outAux->setChecked(s.output == 1);
    m_outMix->setChecked(s.output == 2);
    m_tau->setValue(s.tau);
    m_threshold->setValue(s.threshold);
    m_guard->setValue(s.guard);
    m_halfWidth->setValue(s.halfWidth);
    m_loading = false;
    updateEnables();
}

void DivApplet::pushSettings()
{
    auto& d = anan::AnanDiversity::instance();
    anan::AnanDivSettings s = d.settings();
    s.enabled = m_divBtn->isChecked();
    s.autoOn = m_autoBtn->isChecked();
    s.mode = m_mode->currentIndex();
    s.refAdc = m_refAdc->currentIndex();
    s.hold = m_holdBtn->isChecked();
    s.combine = m_combineBtn->isChecked();
    if (!s.autoOn) {
        // With AUTO on the sliders show the estimator's values: the manual
        // ones are kept for when it goes off.
        s.gainDb = m_gain->value() / 2.0;
        s.phaseDeg = m_phase->value();
    }
    s.output = m_outRef->isChecked() ? 0 : m_outAux->isChecked() ? 1 : 2;
    s.tau = m_tau->value();
    s.threshold = m_threshold->value();
    s.guard = m_guard->value();
    s.halfWidth = m_halfWidth->value();
    d.setSettings(s);
    m_saveTimer->start();
    updateEnables();
    refresh();
}

void DivApplet::updateEnables()
{
    const bool on = m_divBtn->isChecked();
    const bool autoOn = m_autoBtn->isChecked();
    m_autoBtn->setEnabled(on);
    m_mode->setEnabled(on && autoOn);
    m_acquireBtn->setEnabled(on && autoOn && m_mode->currentIndex() >= 1);   // build 1205: and Auto
    m_gain->setEnabled(on && !autoOn);
    m_phase->setEnabled(on && !autoOn);
    for (QPushButton* b : {m_outRef, m_outAux, m_outMix})
        b->setEnabled(on);
    m_holdBtn->setEnabled(on && autoOn);
    m_combineBtn->setEnabled(on && autoOn);
    m_copyBtn->setEnabled(on && autoOn);
    m_restartBtn->setEnabled(on && autoOn);
    if (m_polar)
        m_polar->setEditable(on && !autoOn);   // build 1197
}

void DivApplet::refresh()
{
    const anan::AnanDivSettings s = anan::AnanDiversity::instance().settings();
    const anan::AnanDivStatus st = anan::AnanDiversity::instance().status();
    const bool fresh = st.updatedMs > 0 && QDateTime::currentMSecsSinceEpoch() - st.updatedMs < 1500;

    // Availability
    QString reason;
    if (!fresh)
        reason = tr("No radio streaming (ANAN)");   // build 1201: Protocol 1 too
    else if (!st.available)
        reason = tr("Not available: %1").arg(st.reason);
    m_reason->setText(reason);
    m_reason->setVisible(!reason.isEmpty() && s.enabled);

    const auto& in = st.info;
    const int state = static_cast<int>(in[0]);
    const bool estRuns = fresh && st.feeding && s.autoOn;
    const bool nulling = estRuns && state == 2;
    m_lastNulling = nulling;
    if (estRuns) {
        m_lastMag = in[10];
        m_lastPhaseDeg = in[11] * 180.0 / std::numbers::pi;
    }

    // The state, in a word or two (WDSP Guide 8.7.8)
    QString lampText, lampBg = QStringLiteral("#1a2a3a"), lampFg = QStringLiteral("#8090a0"), text;
    if (!s.enabled) {
        lampText = tr("OFF");
    } else if (!fresh || !st.available) {
        lampText = tr("N/A");
        lampBg = QStringLiteral("#5a3a10");
        lampFg = QStringLiteral("#ffd080");
    } else if (!st.feeding) {
        lampText = tr("WAIT");
        lampBg = QStringLiteral("#2a3a4a");
        lampFg = QStringLiteral("#c8d8e8");
        text = tr("PureSignal holds the pair, or the radio is starting");
    } else if (!s.autoOn) {
        lampText = tr("MANUAL");
        lampBg = QStringLiteral("#0070c0");
        lampFg = QStringLiteral("#ffffff");
        text = s.output == 2 ? tr("Gain %1, phase %2°").arg(db1(s.gainDb)).arg(int(std::lround(s.phaseDeg)))
                             : (s.output == 0 ? tr("Main antenna alone") : tr("Aux antenna alone"));
    } else {
        // Build 1205: the mode in force (Passband Auto is Wideband in the
        // digital modes).
        const int mode = st.modeInForce >= 0 ? st.modeInForce : s.mode;
        switch (state) {
        case 1:
            lampText = mode == 1 ? tr("ACQUIRE") : mode == 2 ? tr("SEARCH") : tr("START");
            lampBg = QStringLiteral("#0a5a90");
            lampFg = QStringLiteral("#ffffff");
            text = mode == 1 ? tr("Acquiring...") : mode == 2 ? tr("Searching...") : tr("Starting...");
            if (mode >= 1 && st.search[0] > 0)
                text = tr("Searching %1 / %2").arg(int(st.search[1])).arg(int(st.search[2]));
            break;
        case 2:
            lampText = tr("NULLING");
            lampBg = QStringLiteral("#1d8a3a");
            lampFg = QStringLiteral("#ffffff");
            text = tr("Nulling %1").arg(db1(in[4]));
            break;
        case 3:
            lampText = tr("NO NOISE");
            text = tr("No local noise -- the main antenna passes as it is");
            break;
        case 4:
            lampText = tr("HELD");
            lampBg = QStringLiteral("#a08010");
            lampFg = QStringLiteral("#0b0e12");
            text = tr("Held, %1").arg(db1(in[4]));
            break;
        case 5:
            lampText = mode == 2 ? tr("NO NNR") : tr("ACQUIRE?");
            lampBg = QStringLiteral("#c06010");
            lampFg = QStringLiteral("#ffffff");
            text = mode == 2 ? tr("NNR unavailable at this sample rate -- use Passband")
                             : tr("Press Acquire while the interference is heard alone");
            break;
        case 6:
            lampText = tr("HOLDING");
            lampBg = QStringLiteral("#a08010");
            lampFg = QStringLiteral("#0b0e12");
            text = tr("Holding -- the interference is covered");
            break;
        default:
            lampText = tr("OFF");
            break;
        }
        if (s.output != 2)
            text = tr("Not heard: Hear is not Mix");
        else if (s.mode == 2 && st.modeInForce == 0)
            text += tr(" (Passband Auto: Wideband in the digital modes)");
        else if (s.combine && st.combine[0] == 3.0)
            text += tr(", combining %1%2").arg(st.combine[5] >= 0.0 ? QStringLiteral("+") : QString()).arg(db1(st.combine[5]));
        if (in[9] > 0.0)
            text += tr(" (sync events %1: the radio's streams slip)").arg(int(in[9]));
    }
    m_stateLamp->setText(lampText);
    setLamp(m_stateLamp, lampBg, lampFg);
    // Build 1194: cut at the width the line has (the panel does not follow the text).
    {
        const QString shown = m_stateText->fontMetrics().elidedText(
            text, Qt::ElideRight, std::max(1, m_stateText->width()));
        if (m_stateText->text() != shown)
            m_stateText->setText(shown);
        if (m_stateText->toolTip() != text)
            m_stateText->setToolTip(text);
    }

    // The sliders show the estimator's multiplier while AUTO runs.
    if (s.autoOn && estRuns) {
        const QSignalBlocker b1(m_gain), b2(m_phase);
        const double gdb = in[10] > 0.0 ? 20.0 * std::log10(in[10]) : -40.0;
        m_gain->setValue(static_cast<int>(std::lround(std::clamp(gdb, -40.0, 20.0) * 2.0)));
        m_phase->setValue(static_cast<int>(std::lround(m_lastPhaseDeg)));
    } else if (s.autoOn) {
        const QSignalBlocker b1(m_gain), b2(m_phase);
        m_gain->setValue(static_cast<int>(std::lround(s.gainDb * 2.0)));
        m_phase->setValue(static_cast<int>(std::lround(s.phaseDeg)));
    }
    m_gainValue->setText(db1(m_gain->value() / 2.0));
    m_phaseValue->setText(QString::number(m_phase->value()) + QStringLiteral("°"));

    // Build 1195: the graphs follow always (the history is there when the
    // window opens), the readings while the Div View window is shown.
    if (st.seq == m_lastSeq)
        return;
    m_lastSeq = st.seq;

    // Graphs
    {
        const double a = std::pow(10.0, s.gainDb / 20.0), ph = s.phaseDeg * std::numbers::pi / 180.0;
        m_polar->setManual(a * std::cos(ph), a * std::sin(ph));
        if (estRuns)
            m_polar->push(in[10] * std::cos(in[11]), in[10] * std::sin(in[11]), nulling);
        m_history->push(estRuns ? in[4] : 0.0, estRuns ? -std::abs(in[2]) : 0.0, estRuns ? in[1] : 0.0);
    }

    if (!m_view || !m_view->isVisible())
        return;
    // Readings
    static const char* kStates[] = {"off", "acquiring", "nulling", "low coherence", "held", "unacquired", "obscured"};
    const auto setI = [this](int i, const QString& t) { m_info[i]->setText(t); };
    setI(0, st.feeding ? tr("the mix") : tr("its own DDC"));
    setI(1, st.rateHz > 0 ? QStringLiteral("%1 kHz").arg(st.rateHz / 1000) : QStringLiteral("--"));
    setI(2, state >= 0 && state <= 6 ? QString::fromLatin1(kStates[state]) : QString::number(state));
    setI(3, QString::number(in[1], 'f', 3));
    setI(4, db1(in[2]));
    setI(5, db1(in[3]));
    setI(6, db1(in[4]));
    setI(7, QString::number(in[5] * 100.0, 'f', 0) + QStringLiteral(" %"));
    setI(8, QString::number(in[6] * 1e6, 'f', 3) + QStringLiteral(" µs"));
    setI(9, QString::number(qint64(in[7])));
    setI(10, QString::number(qint64(in[8])));
    setI(11, QString::number(qint64(in[9])));
    setI(12, QString::number(in[10], 'f', 3) + QStringLiteral(" (") + db1(in[10] > 0.0 ? 20.0 * std::log10(in[10]) : -200.0) + QStringLiteral(")"));
    setI(13, QString::number(in[11] * 180.0 / std::numbers::pi, 'f', 1) + QStringLiteral("°"));
    setI(14, QString::number(qint64(in[12])));
    setI(15, QStringLiteral("%1 / %2 Hz").arg(qint64(in[13])).arg(in[14], 0, 'f', 1));
    setI(16, QString::number(in[15], 'f', 2) + QStringLiteral(" smp"));
    setI(17, QString::number(st.refLevelDb, 'f', 1) + QStringLiteral(" dBFS"));
    setI(18, QString::number(st.auxLevelDb, 'f', 1) + QStringLiteral(" dBFS"));
    setI(19, QString::number(st.outLevelDb, 'f', 1) + QStringLiteral(" dBFS"));
    static const char* kCmb[] = {"off", "waiting", "no signal", "combining"};
    const int cs = static_cast<int>(st.combine[0]);
    setI(20, QStringLiteral("%1, %2").arg(cs >= 0 && cs <= 3 ? QString::fromLatin1(kCmb[cs]) : QString::number(cs), db1(st.combine[5])));
    setI(21, QStringLiteral("%1 / %2").arg(db1(st.combine[1]), db1(st.combine[2])));
    setI(22, QStringLiteral("%1 / %2").arg(db1(st.combine[3]), db1(st.combine[4])));
    setI(23, QStringLiteral("looks %1, %2 / %3, coh %4").arg(qint64(st.search[0])).arg(qint64(st.search[1]))
                 .arg(qint64(st.search[2])).arg(st.search[3], 0, 'f', 2));
}

} // namespace AetherSDR
