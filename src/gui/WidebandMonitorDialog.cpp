#include "gui/WidebandMonitorDialog.h"

#include "core/AppSettings.h"
#include "core/backends/anan/P2Transport.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/micron/MicronTransport.h"   // build 934
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QShowEvent>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace AetherSDR {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kAdcRateHz = 122.88e6;
constexpr double kNyquistHz = kAdcRateHz / 2.0;
constexpr int kFftSize = 16384;            // one frame: 32 packets x 512
constexpr int kBins = kFftSize / 2 + 1;
constexpr int kAxisH = 18;                 // frequency labels under the trace
constexpr int kLeftW = 46;                 // dB labels
// MicronSDR branch, build 934: the Micron's ADC runs at 76.8 MHz.
constexpr double kMicronNyquistHz = 38.4e6;

struct HamBand { double lo, hi; };
constexpr HamBand kHamBands[] = {
    {1.8e6, 2.0e6},   {3.5e6, 4.0e6},     {5.06e6, 5.45e6},   {7.0e6, 7.3e6},
    {10.1e6, 10.15e6}, {14.0e6, 14.35e6}, {18.068e6, 18.168e6}, {21.0e6, 21.45e6},
    {24.89e6, 24.99e6}, {28.0e6, 29.7e6}, {50.0e6, 54.0e6}};

QRgb paletteColor(float t)
{
    // Black -> blue -> cyan -> yellow -> red -> white.
    t = std::clamp(t, 0.0f, 1.0f);
    struct Stop { float t; int r, g, b; };
    static constexpr Stop kStops[] = {
        {0.00f, 0, 0, 0},     {0.20f, 0, 0, 140},   {0.40f, 0, 160, 220},
        {0.60f, 230, 230, 0}, {0.80f, 240, 60, 0},  {1.00f, 255, 255, 255}};
    for (int i = 1; i < 6; ++i) {
        if (t <= kStops[i].t) {
            const float u = (t - kStops[i - 1].t) / (kStops[i].t - kStops[i - 1].t);
            const auto mix = [u](int a, int b) { return int(a + (b - a) * u); };
            return qRgb(mix(kStops[i - 1].r, kStops[i].r), mix(kStops[i - 1].g, kStops[i].g),
                        mix(kStops[i - 1].b, kStops[i].b));
        }
    }
    return qRgb(255, 255, 255);
}

QString mhzText(double hz)
{
    return QStringLiteral("%1 MHz").arg(hz / 1.0e6, 0, 'f', 3);
}

} // namespace

// ── View ─────────────────────────────────────────────────────────────────────

WidebandView::WidebandView(QWidget* parent)
    : QWidget(parent)
{
    setMouseTracking(true);
    setMinimumSize(600, 360);
    setCursor(Qt::CrossCursor);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setContextMenuPolicy(Qt::PreventContextMenu);   // build 684: the right button drags
}

QRect WidebandView::plotRect() const
{
    const int h = height() - kAxisH;
    return QRect(kLeftW, 0, width() - kLeftW, std::max(40, h * 55 / 100));
}

QRect WidebandView::waterfallRect() const
{
    const QRect p = plotRect();
    const int top = p.bottom() + 1 + kAxisH;
    return QRect(kLeftW, top, width() - kLeftW, std::max(1, height() - top));
}

double WidebandView::xToHz(int x) const
{
    const QRect p = plotRect();
    const double t = double(x - p.left()) / std::max(1, p.width() - 1);
    return m_viewLo + t * (m_viewHi - m_viewLo);
}

int WidebandView::hzToX(double hz) const
{
    const QRect p = plotRect();
    return p.left() + int(std::lround((hz - m_viewLo) / (m_viewHi - m_viewLo) * (p.width() - 1)));
}

float WidebandView::levelAt(double hz) const
{
    if (m_db.empty() || m_binHz <= 0.0)
        return m_bottom;
    const int b = std::clamp(int(std::lround(hz / m_binHz)), 0, int(m_db.size()) - 1);
    return m_db[std::size_t(b)];
}

void WidebandView::clampView()
{
    const double minSpan = 200e3;
    double span = std::clamp(m_viewHi - m_viewLo, minSpan, m_nyq);
    double lo = std::clamp(m_viewLo, 0.0, m_nyq - span);
    m_viewLo = lo;
    m_viewHi = lo + span;
}

void WidebandView::setFrame(const std::vector<float>& db, double binHz)
{
    m_db = db;
    m_binHz = binHz;
    addWaterfallRow();
    update();
}

void WidebandView::setTrace(const std::vector<float>& db, double binHz, bool addRow)
{
    m_db = db;
    m_binHz = binHz;
    if (addRow)
        addWaterfallRow();
    update();
}

void WidebandView::setNyquistHz(double hz)
{
    if (!(hz > 0.0) || hz == m_nyq)
        return;
    m_nyq = hz;
    m_viewLo = 0.0;
    m_viewHi = hz;
    m_db.clear();
    m_binHz = 0.0;
    clearWaterfall();
}

void WidebandView::setLevels(float topDb, float bottomDb)
{
    m_top = topDb;
    m_bottom = std::min(bottomDb, topDb - 10.0f);
    update();
}

void WidebandView::setMarkerHz(double hz)
{
    if (hz == m_markerHz)
        return;
    m_markerHz = hz;
    update();
}

void WidebandView::clearWaterfall()
{
    const QRect w = waterfallRect();
    m_wf = QImage(std::max(1, w.width()), std::max(1, w.height()), QImage::Format_RGB32);
    m_wf.fill(Qt::black);
    update();
}

void WidebandView::addWaterfallRow()
{
    if (m_wf.isNull() || m_db.empty() || m_binHz <= 0.0)
        return;
    const int w = m_wf.width();
    const int h = m_wf.height();
    if (h > 1) {
        const int bpl = int(m_wf.bytesPerLine());
        uchar* bits = m_wf.bits();
        std::memmove(bits + bpl, bits, std::size_t(bpl) * std::size_t(h - 1));
    }
    auto* row = reinterpret_cast<QRgb*>(m_wf.scanLine(0));
    const float range = std::max(1.0f, m_top - m_bottom);
    for (int x = 0; x < w; ++x) {
        const double hz0 = m_viewLo + (m_viewHi - m_viewLo) * double(x) / w;
        const double hz1 = m_viewLo + (m_viewHi - m_viewLo) * double(x + 1) / w;
        int b0 = int(hz0 / m_binHz), b1 = std::max(b0 + 1, int(hz1 / m_binHz));
        b0 = std::clamp(b0, 0, int(m_db.size()) - 1);
        b1 = std::clamp(b1, b0 + 1, int(m_db.size()));
        float v = -1000.0f;
        for (int b = b0; b < b1; ++b)
            v = std::max(v, m_db[std::size_t(b)]);
        row[x] = paletteColor((v - m_bottom) / range);
    }
}

void WidebandView::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    clearWaterfall();
}

void WidebandView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), QColor(10, 14, 20));
    const QRect pr = plotRect();
    p.fillRect(pr, QColor(4, 8, 14));

    // Amateur bands, shaded.
    for (const HamBand& b : kHamBands) {
        if (b.hi < m_viewLo || b.lo > m_viewHi)
            continue;
        const int x0 = std::max(pr.left(), hzToX(b.lo));
        const int x1 = std::min(pr.right(), std::max(x0 + 1, hzToX(b.hi)));
        p.fillRect(QRect(x0, pr.top(), x1 - x0 + 1, pr.height()), QColor(30, 60, 40, 140));
    }

    // dB grid.
    QFont f = font();
    f.setPixelSize(10);
    p.setFont(f);
    const float range = std::max(1.0f, m_top - m_bottom);
    const int stepDb = range > 80 ? 20 : 10;
    for (int d = int(std::ceil(m_bottom / stepDb)) * stepDb; d <= m_top; d += stepDb) {
        const int y = pr.top() + int((m_top - d) / range * (pr.height() - 1));
        p.setPen(QColor(40, 50, 62));
        p.drawLine(pr.left(), y, pr.right(), y);
        p.setPen(QColor(140, 155, 170));
        p.drawText(QRect(0, y - 7, kLeftW - 4, 14), Qt::AlignRight | Qt::AlignVCenter,
                   QString::number(d));
    }

    // Frequency grid.
    const double span = m_viewHi - m_viewLo;
    const double steps[] = {50e3, 100e3, 250e3, 500e3, 1e6, 2e6, 5e6, 10e6};
    double step = 10e6;
    for (double s : steps)
        if (span / s <= 14) { step = s; break; }
    for (double hz = std::ceil(m_viewLo / step) * step; hz <= m_viewHi; hz += step) {
        const int x = hzToX(hz);
        p.setPen(QColor(40, 50, 62));
        p.drawLine(x, pr.top(), x, pr.bottom());
        p.setPen(QColor(140, 155, 170));
        const QString t = step >= 1e6 ? QString::number(hz / 1e6, 'f', 0)
                                      : QString::number(hz / 1e6, 'f', step >= 100e3 ? 1 : 2);
        p.drawText(QRect(x - 30, pr.bottom() + 2, 60, kAxisH - 2), Qt::AlignCenter, t);
    }

    // Trace: peak of the bins under each pixel.
    if (!m_db.empty() && m_binHz > 0.0) {
        QPolygonF poly;
        poly.reserve(pr.width());
        for (int x = pr.left(); x <= pr.right(); ++x) {
            const double hz0 = xToHz(x);
            const double hz1 = xToHz(x + 1);
            int b0 = std::clamp(int(hz0 / m_binHz), 0, int(m_db.size()) - 1);
            int b1 = std::clamp(std::max(b0 + 1, int(hz1 / m_binHz)), b0 + 1, int(m_db.size()));
            float v = -1000.0f;
            for (int b = b0; b < b1; ++b)
                v = std::max(v, m_db[std::size_t(b)]);
            const double y = pr.top() + (m_top - std::clamp(v, m_bottom, m_top)) / range * (pr.height() - 1);
            poly << QPointF(x, y);
        }
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(0, 200, 255), 1.0));
        p.drawPolyline(poly);
        p.setRenderHint(QPainter::Antialiasing, false);
    }

    // Receiver marker.
    if (m_markerHz > m_viewLo && m_markerHz < m_viewHi) {
        const int x = hzToX(m_markerHz);
        p.setPen(QPen(QColor(255, 70, 70), 1));
        p.drawLine(x, pr.top(), x, pr.bottom());
        p.drawLine(x, waterfallRect().top(), x, waterfallRect().top() + 6);
    }

    const QRect wr = waterfallRect();
    if (!m_wf.isNull())
        p.drawImage(wr.topLeft(), m_wf);
}

void WidebandView::mouseMoveEvent(QMouseEvent* event)
{
    const int x = int(event->position().x());
    if (m_dragging) {
        const QRect pr = plotRect();
        const double hzPerPx = (m_viewHi - m_viewLo) / std::max(1, pr.width());
        const double span = m_viewHi - m_viewLo;
        m_viewLo = m_dragLo - (x - m_dragX) * hzPerPx;
        m_viewHi = m_viewLo + span;
        clampView();
        update();
        return;
    }
    if (x >= kLeftW) {
        const double hz = xToHz(x);
        emit hoverInfo(QStringLiteral("%1   %2 dBFS").arg(mhzText(hz))
                           .arg(double(levelAt(hz)), 0, 'f', 1));
    }
}

void WidebandView::mousePressEvent(QMouseEvent* event)
{
    // ANAN fork build 684 (operator, 24.11): the zoomed view drags with the
    // right button too, as the panadapter does.
    if (!m_dragging && (event->button() == Qt::LeftButton || event->button() == Qt::RightButton)) {
        m_dragging = true;
        m_dragButton = event->button();
        m_dragX = int(event->position().x());
        m_dragLo = m_viewLo;
    }
}

void WidebandView::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_dragging && event->button() == m_dragButton) {
        m_dragging = false;
        m_dragButton = Qt::NoButton;
        if (std::abs(int(event->position().x()) - m_dragX) > 2) {
            clearWaterfall();
            emit viewChanged();   // build 934
        }
    }
}

void WidebandView::mouseDoubleClickEvent(QMouseEvent* event)
{
    m_dragging = false;
    const int x = int(event->position().x());
    if (x >= kLeftW)
        emit tuneRequested(xToHz(x));
}

void WidebandView::wheelEvent(QWheelEvent* event)
{
    const int x = int(event->position().x());
    const double anchor = xToHz(std::max(x, kLeftW));
    const double factor = event->angleDelta().y() > 0 ? 0.8 : 1.25;
    m_viewLo = anchor - (anchor - m_viewLo) * factor;
    m_viewHi = anchor + (m_viewHi - anchor) * factor;
    clampView();
    clearWaterfall();
    emit viewChanged();   // build 934
}

void WidebandView::leaveEvent(QEvent*)
{
    emit hoverInfo(QString());
}

// ── Dialog ───────────────────────────────────────────────────────────────────

WidebandMonitorDialog::WidebandMonitorDialog(RadioModel* model, QWidget* parent)
    : PersistentDialog(QStringLiteral("Wideband Monitor"), QStringLiteral("WidebandMonitorGeometry"),
                       parent)
    , m_model(model)
{
    auto& st = AppSettings::instance();
    auto* vbox = new QVBoxLayout(bodyWidget());
    vbox->setSpacing(6);

    auto* row = new QHBoxLayout;
    row->setSpacing(6);
    auto addLabel = [row](const QString& t) {
        auto* l = new QLabel(t);
        row->addWidget(l);
        return l;
    };
    m_adcLabel = addLabel(QStringLiteral("ADC:"));
    m_adcCombo = new QComboBox;
    m_adcCombo->addItem(QStringLiteral("ADC1 (ANT1-3)"), 0);
    m_adcCombo->addItem(QStringLiteral("ADC2 (RX2 in)"), 1);
    m_adcCombo->setCurrentIndex(std::clamp(st.value(QStringLiteral("AnanWbAdc"), 0).toInt(), 0, 1));
    row->addWidget(m_adcCombo);
    m_rateLabel = addLabel(QStringLiteral("Update:"));
    m_rateCombo = new QComboBox;
    for (int ms : {20, 50, 100, 200})
        m_rateCombo->addItem(QStringLiteral("%1 ms").arg(ms), ms);
    {
        const int ms = st.value(QStringLiteral("AnanWbRateMs"), 50).toInt();
        const int i = m_rateCombo->findData(ms);
        m_rateCombo->setCurrentIndex(i >= 0 ? i : 1);
    }
    row->addWidget(m_rateCombo);
    // MicronSDR branch, build 934 (operator, 30.11: "if you are not sure of
    // some timings, make fields, I will find the best values"): the sweep's
    // timings, shown on the Micron only (the ADC and Update fields are not).
    {
        m_micronBox = new QWidget;
        auto* mrow0 = new QHBoxLayout(m_micronBox);
        mrow0->setContentsMargins(0, 0, 0, 0);
        mrow0->setSpacing(6);
        // Build 938 (operator, 1.12: "leave the main receiver alone; WB from
        // the second receiver at 1536 kHz, our own FFT"): the source -- RX1
        // (the panadapter goes on as it is) or the band scope sweep (934).
        mrow0->addWidget(new QLabel(QStringLiteral("Source:")));
        m_sourceCombo = new QComboBox;
        m_sourceCombo->addItem(QStringLiteral("RX1"), 1);
        m_sourceCombo->addItem(QStringLiteral("BS0"), 0);
        {
            const int i = m_sourceCombo->findData(st.value(QStringLiteral("MicronWbSource"), 1).toInt());
            m_sourceCombo->setCurrentIndex(i >= 0 ? i : 0);
        }
        m_sourceCombo->setToolTip(QStringLiteral(
            "RX1: the second receiver swept, our FFT (the panadapter is not touched). "
            "BS0: the band scope swept (the panadapter stands still)"));
        mrow0->addWidget(m_sourceCombo);
        // The band scope sweep's fields (build 934).
        m_bs0Box = new QWidget;
        auto* mrow = new QHBoxLayout(m_bs0Box);
        mrow->setContentsMargins(0, 0, 0, 0);
        mrow->setSpacing(6);
        mrow0->addWidget(m_bs0Box);
        auto mlabel = [mrow](const QString& t) { mrow->addWidget(new QLabel(t)); };
        mlabel(QStringLiteral("Period:"));
        m_periodCombo = new QComboBox;
        m_periodCombo->addItem(QStringLiteral("25 ms"), 2);
        m_periodCombo->addItem(QStringLiteral("50 ms"), 1);
        m_periodCombo->addItem(QStringLiteral("100 ms"), 0);
        {
            const int i = m_periodCombo->findData(st.value(QStringLiteral("MicronWbPeriod"), 2).toInt());
            m_periodCombo->setCurrentIndex(i >= 0 ? i : 0);
        }
        m_periodCombo->setToolTip(QStringLiteral(
            "Band scope frame period during the sweep (UCP 41)"));
        mrow->addWidget(m_periodCombo);
        auto spin = [&st](QHBoxLayout* lay, const QString& key, int lo, int hi, int def,
                          const QString& suffix, const QString& tip) {
            auto* sp = new QSpinBox;
            sp->setRange(lo, hi);
            sp->setValue(std::clamp(st.value(key, def).toInt(), lo, hi));
            if (!suffix.isEmpty())
                sp->setSuffix(suffix);
            sp->setToolTip(tip);
            lay->addWidget(sp);
            return sp;
        };
        mlabel(QStringLiteral("Skip:"));
        m_skipSpin = spin(mrow, QStringLiteral("MicronWbSkip"), 0, 8, 1, QString(),
                          QStringLiteral("Complete frames dropped after the device takes a new "
                                         "band scope frequency (they may hold the old one)"));
        mlabel(QStringLiteral("Settle:"));
        m_settleSpin = spin(mrow, QStringLiteral("MicronWbSettleMs"), 0, 2000, 0, QStringLiteral(" ms"),
                            QStringLiteral("Frames arriving sooner than this after the retune "
                                           "are not used either"));
        mlabel(QStringLiteral("Frames:"));
        m_framesSpin = spin(mrow, QStringLiteral("MicronWbFrames"), 1, 20, 2, QString(),
                            QStringLiteral("Frames averaged (power) for one 1536 kHz part"));
        mlabel(QStringLiteral("Edge cut:"));
        m_cutSpin = spin(mrow, QStringLiteral("MicronWbCutPct"), 0, 40, 10, QStringLiteral(" %"),
                         QStringLiteral("Each part's edges left out, % of 1536 kHz per side "
                                        "(the parts then overlap)"));
        // Build 936: the sweep's frame holding the panadapter's band to the
        // panadapter (build 935) -- on / off, to compare the sweep's speed.
        m_panFeedBox = new QCheckBox(QStringLiteral("Pan"));
        m_panFeedBox->setChecked(st.value(QStringLiteral("MicronWbFeedPan"), true).toBool());
        m_panFeedBox->setToolTip(QStringLiteral(
            "The part holding the panadapter's band also draws the panadapter and "
            "the waterfall (once a sweep)"));
        mrow->addWidget(m_panFeedBox);
        // Build 938: RX1's fields (the timings are the operator's to find).
        m_rx1Box = new QWidget;
        auto* rrow = new QHBoxLayout(m_rx1Box);
        rrow->setContentsMargins(0, 0, 0, 0);
        rrow->setSpacing(6);
        mrow0->addWidget(m_rx1Box);
        auto rlabel = [rrow](const QString& t) { rrow->addWidget(new QLabel(t)); };
        auto combo = [&st, rrow](const QString& key, const QList<QPair<QString, int>>& items, int def,
                                 const QString& tip) {
            auto* c = new QComboBox;
            for (const auto& it : items)
                c->addItem(it.first, it.second);
            const int i = c->findData(st.value(key, def).toInt());
            c->setCurrentIndex(i >= 0 ? i : c->findData(def));
            c->setToolTip(tip);
            rrow->addWidget(c);
            return c;
        };
        rlabel(QStringLiteral("Rate:"));
        m_rx1RateCombo = combo(QStringLiteral("MicronWbRx1Rate"),
                               {{QStringLiteral("1536 kHz"), 5}, {QStringLiteral("768 kHz"), 4},
                                {QStringLiteral("384 kHz"), 3}, {QStringLiteral("192 kHz"), 2}},
                               5, QStringLiteral("RX1 sample rate = the width of one part (UCP 40)"));
        rlabel(QStringLiteral("FFT:"));
        m_rx1FftCombo = combo(QStringLiteral("MicronWbRx1Fft"),
                              {{QStringLiteral("1024"), 1024}, {QStringLiteral("2048"), 2048},
                               {QStringLiteral("4096"), 4096}, {QStringLiteral("8192"), 8192},
                               {QStringLiteral("16384"), 16384}},
                              4096, QStringLiteral("FFT size (bin = rate / size; 4096 at 1536 kHz: 375 Hz)"));
        rlabel(QStringLiteral("Settle:"));
        m_rx1SettleSpin = spin(rrow, QStringLiteral("MicronWbRx1Settle"), 0, 200000, 1024, QString(),
                               QStringLiteral("RX1 samples dropped after the device reports the new "
                                              "frequency (the receiver's filters settle)"));
        rlabel(QStringLiteral("FFTs:"));
        m_rx1AvgSpin = spin(rrow, QStringLiteral("MicronWbRx1Avg"), 1, 64, 4, QString(),
                            QStringLiteral("FFTs averaged (power) for one part, back to back"));
        rlabel(QStringLiteral("Edge cut:"));
        m_rx1CutSpin = spin(rrow, QStringLiteral("MicronWbRx1CutPct"), 0, 40, 10, QStringLiteral(" %"),
                            QStringLiteral("Each part's edges left out, % of the rate per side"));
        rlabel(QStringLiteral("USB:"));
        m_rx1UsbCombo = combo(QStringLiteral("MicronWbRx1Usb"),
                              {{QStringLiteral("1 KB"), 1024}, {QStringLiteral("4 KB"), 4096},
                               {QStringLiteral("16 KB"), 16384}, {QStringLiteral("64 KB"), 65536}},
                              16384, QStringLiteral("FTDI USB transfer and read size while RX1 runs "
                                                    "(1 KB = MicronSDR's; RX1 at 1536 kHz is ~9.5 MB/s)"));
        m_rx1EchoBox = new QCheckBox(QStringLiteral("Echo"));
        m_rx1EchoBox->setChecked(st.value(QStringLiteral("MicronWbRx1Echo"), true).toBool());
        m_rx1EchoBox->setToolTip(QStringLiteral(
            "Wait for the device to report the new RX1 frequency / rate (UCP 22-25, 40) "
            "before counting the samples"));
        rrow->addWidget(m_rx1EchoBox);
        m_rx1InvertBox = new QCheckBox(QStringLiteral("Reverse"));
        m_rx1InvertBox->setChecked(st.value(QStringLiteral("MicronWbRx1Invert"), false).toBool());
        m_rx1InvertBox->setToolTip(QStringLiteral("The spectrum of each part reversed (if RX1 comes mirrored)"));
        rrow->addWidget(m_rx1InvertBox);
        row->addWidget(m_micronBox);
        m_micronBox->setVisible(false);
    }
    // ANAN fork build 683 (operator, 24.11): "BPF Bypass" -- the receive
    // filter bank of the ADC shown bypassed while on, so the whole range
    // comes through. Off whenever the window opens or closes; not stored.
    // Build 685: on Protocol 1 too (OUR ERROR in 683: it went to Protocol 2
    // only, though the window works on both).
    // Build 689 (operator, 24.11): a check box, at the end of the group (after
    // Bottom), not a button after Update.
    m_bypassBtn = new QCheckBox(QStringLiteral("BPF Bypass"));
    m_bypassBtn->setToolTip(QStringLiteral(
        "Bypass the receive band-pass filters of the ADC shown (off when the window closes)"));
    addLabel(QStringLiteral("Average:"));
    m_avgSpin = new QSpinBox;
    m_avgSpin->setRange(1, 50);
    m_avgSpin->setValue(st.value(QStringLiteral("AnanWbAverage"), 8).toInt());
    m_avgSpin->setToolTip(QStringLiteral("Frames averaged (power, exponential)"));
    row->addWidget(m_avgSpin);
    addLabel(QStringLiteral("Top:"));
    m_topSpin = new QSpinBox;
    m_topSpin->setRange(-100, 20);
    m_topSpin->setSuffix(QStringLiteral(" dB"));
    m_topSpin->setValue(st.value(QStringLiteral("AnanWbTopDb"), -20).toInt());
    row->addWidget(m_topSpin);
    addLabel(QStringLiteral("Bottom:"));
    m_bottomSpin = new QSpinBox;
    m_bottomSpin->setRange(-180, -20);
    m_bottomSpin->setSuffix(QStringLiteral(" dB"));
    m_bottomSpin->setValue(st.value(QStringLiteral("AnanWbBottomDb"), -130).toInt());
    row->addWidget(m_bottomSpin);
    row->addWidget(m_bypassBtn);   // build 689: the last of the group
    row->addStretch(1);
    m_info = new QLabel;
    m_info->setMinimumWidth(190);
    m_info->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    row->addWidget(m_info);
    vbox->addLayout(row);

    m_view = new WidebandView;
    m_view->setLevels(float(m_topSpin->value()), float(m_bottomSpin->value()));
    vbox->addWidget(m_view, 1);

    m_status = new QLabel(QStringLiteral(
        "Raw ADC spectrum, 0 - 61.44 MHz, 7.5 kHz bins (dBFS per bin). Wheel: zoom, "
        "drag (left or right button): pan, double-click: tune the active receiver."));
    m_status->setWordWrap(true);
    vbox->addWidget(m_status);

    // FFT tables.
    m_window.resize(kFftSize);
    double sum = 0.0;
    for (int n = 0; n < kFftSize; ++n) {
        const double a = 2.0 * kPi * n / (kFftSize - 1);
        // 4-term Blackman-Harris (-92 dB side lobes).
        const double w = 0.35875 - 0.48829 * std::cos(a) + 0.14128 * std::cos(2 * a)
                         - 0.01168 * std::cos(3 * a);
        m_window[std::size_t(n)] = float(w);
        sum += w;
    }
    m_windowSum = float(sum);
    m_bitrev.resize(kFftSize);
    int bits = 0;
    while ((1 << bits) < kFftSize)
        ++bits;
    for (int i = 0; i < kFftSize; ++i) {
        int r = 0;
        for (int b = 0; b < bits; ++b)
            if (i & (1 << b))
                r |= 1 << (bits - 1 - b);
        m_bitrev[std::size_t(i)] = r;
    }
    m_re.resize(kFftSize);
    m_im.resize(kFftSize);

    connect(m_view, &WidebandView::hoverInfo, m_info, &QLabel::setText);
    connect(m_view, &WidebandView::tuneRequested, this, [this](double hz) {
        if (!m_model)
            return;
        for (SliceModel* s : m_model->slices()) {
            if (s && s->isActive()) {
                s->tuneAndRecenter(hz / 1.0e6);
                break;
            }
        }
    });
    auto levelsChanged = [this] {
        m_view->setLevels(float(m_topSpin->value()), float(m_bottomSpin->value()));
        saveSettings();
    };
    connect(m_topSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, levelsChanged);
    connect(m_bottomSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, levelsChanged);
    connect(m_avgSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] { saveSettings(); });
    auto streamChanged = [this] {
        saveSettings();
        m_avgPower.clear();
        m_view->clearWaterfall();
        if (m_enabled)
            pushEnable(true);
    };
    connect(m_adcCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, streamChanged);
    // Build 683: the bypass follows the ADC shown.
    connect(m_bypassBtn, &QCheckBox::toggled, this, [this] { pushBypass(); });
    connect(m_adcCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this] { pushBypass(); });
    connect(m_rateCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, streamChanged);

    // Build 934: the sweep's fields and the view (the sweep covers what is
    // shown) restart the sweep with the new values.
    auto sweepChanged = [this] {
        saveSettings();
        if (m_micron && m_enabled)
            pushEnable(true);
    };
    for (QComboBox* c : {m_periodCombo, m_rx1RateCombo, m_rx1FftCombo, m_rx1UsbCombo})
        connect(c, QOverload<int>::of(&QComboBox::currentIndexChanged), this, sweepChanged);
    for (QSpinBox* sp : {m_skipSpin, m_settleSpin, m_framesSpin, m_cutSpin,
                         m_rx1SettleSpin, m_rx1AvgSpin, m_rx1CutSpin})
        connect(sp, QOverload<int>::of(&QSpinBox::valueChanged), this, sweepChanged);
    for (QCheckBox* b : {m_rx1EchoBox, m_rx1InvertBox})
        connect(b, &QCheckBox::toggled, this, sweepChanged);
    // Build 938: a new source stops the other one and starts this one.
    connect(m_sourceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        saveSettings();
        applySourceUi();
        if (m_micron && m_enabled)
            pushEnable(true);
    });
    connect(m_panFeedBox, &QCheckBox::toggled, this, [this](bool on) {
        saveSettings();
        if (m_micron && m_transport)
            QMetaObject::invokeMethod(m_transport.data(), "setMicronSweepPanFeed",
                                      Qt::QueuedConnection, Q_ARG(bool, on));
    });
    connect(m_view, &WidebandView::viewChanged, this, [this] {
        if (m_micron && m_enabled)
            pushEnable(true);
    });
    // A new backend on every connect: follow it.
    if (m_model) {
        connect(m_model, &RadioModel::capabilitiesChanged, this, [this](bool, const RadioCapabilities&) {
            attachTransport();
            if (m_enabled)
                pushEnable(true);
            pushBypass();   // build 683: a new transport starts without it
        });
    }
    // Receiver marker.
    auto* markerTimer = new QTimer(this);
    markerTimer->setInterval(250);
    connect(markerTimer, &QTimer::timeout, this, [this] {
        if (!m_model)
            return;
        for (SliceModel* s : m_model->slices()) {
            if (s && s->isActive()) {
                m_view->setMarkerHz(s->frequency() * 1.0e6);
                return;
            }
        }
    });
    markerTimer->start();
    resize(1000, 620);
    attachTransport();
}

WidebandMonitorDialog::~WidebandMonitorDialog()
{
    pushEnable(false);
    if (m_transport)   // build 683
        QMetaObject::invokeMethod(m_transport.data(), "setWbBypass", Qt::QueuedConnection,
                                  Q_ARG(int, 0));
}

void WidebandMonitorDialog::pushBypass()
{
    if (!m_transport)
        return;
    const int mask = (m_bypassBtn && m_bypassBtn->isChecked() && isVisible())
        ? (1 << m_adcCombo->currentData().toInt()) : 0;
    QMetaObject::invokeMethod(m_transport.data(), "setWbBypass", Qt::QueuedConnection,
                              Q_ARG(int, mask));
}

void WidebandMonitorDialog::saveSettings()
{
    auto& st = AppSettings::instance();
    st.setValue(QStringLiteral("AnanWbAdc"), m_adcCombo->currentData().toInt());
    st.setValue(QStringLiteral("AnanWbRateMs"), m_rateCombo->currentData().toInt());
    st.setValue(QStringLiteral("AnanWbAverage"), m_avgSpin->value());
    st.setValue(QStringLiteral("AnanWbTopDb"), m_topSpin->value());
    st.setValue(QStringLiteral("AnanWbBottomDb"), m_bottomSpin->value());
    if (m_periodCombo) {   // build 934
        st.setValue(QStringLiteral("MicronWbPeriod"), m_periodCombo->currentData().toInt());
        st.setValue(QStringLiteral("MicronWbSkip"), m_skipSpin->value());
        st.setValue(QStringLiteral("MicronWbSettleMs"), m_settleSpin->value());
        st.setValue(QStringLiteral("MicronWbFrames"), m_framesSpin->value());
        st.setValue(QStringLiteral("MicronWbCutPct"), m_cutSpin->value());
        st.setValue(QStringLiteral("MicronWbFeedPan"), m_panFeedBox->isChecked());
        st.setValue(QStringLiteral("MicronWbSource"), m_sourceCombo->currentData().toInt());
        st.setValue(QStringLiteral("MicronWbRx1Rate"), m_rx1RateCombo->currentData().toInt());
        st.setValue(QStringLiteral("MicronWbRx1Fft"), m_rx1FftCombo->currentData().toInt());
        st.setValue(QStringLiteral("MicronWbRx1Settle"), m_rx1SettleSpin->value());
        st.setValue(QStringLiteral("MicronWbRx1Avg"), m_rx1AvgSpin->value());
        st.setValue(QStringLiteral("MicronWbRx1CutPct"), m_rx1CutSpin->value());
        st.setValue(QStringLiteral("MicronWbRx1Usb"), m_rx1UsbCombo->currentData().toInt());
        st.setValue(QStringLiteral("MicronWbRx1Echo"), m_rx1EchoBox->isChecked());
        st.setValue(QStringLiteral("MicronWbRx1Invert"), m_rx1InvertBox->isChecked());
    }
    st.save();
}

void WidebandMonitorDialog::attachTransport()
{
    QObject* t = nullptr;
    if (m_model) {
        if (auto* be = dynamic_cast<hl2::Hl2Backend*>(m_model->backend()))
            t = be->ananTransport();
    }
    // Build 934: the transport is a MicronTransport for every radio; the
    // Micron mode (set at connect) decides.
    auto* mt = qobject_cast<micron::MicronTransport*>(t);
    const bool micron = mt && mt->micronMode();
    if (t == m_transport.data() && m_frameConn && micron == m_micron)
        return;
    QObject::disconnect(m_frameConn);
    QObject::disconnect(m_segConn);
    QObject::disconnect(m_statsConn);
    QObject::disconnect(m_rx1StatsConn);
    m_rx1StatsConn = {};
    m_frameConn = {};
    m_segConn = {};
    m_statsConn = {};
    m_transport = t;
    applyMicronUi(micron);
    if (!t) {
        m_status->setText(QStringLiteral("No radio connected."));
        qInfo() << "Wideband Monitor: no ANAN P2 transport (radio not connected?)";
        return;
    }
    qInfo() << "Wideband Monitor: attached to the" << (micron ? "Micron-TRX (band scope sweep)" : "ANAN P2 transport");
    m_frameConn = connect(static_cast<anan::P2Transport*>(t), &anan::P2Transport::widebandFrame,
                          this, &WidebandMonitorDialog::onFrame, Qt::QueuedConnection);
    if (mt) {
        m_segConn = connect(mt, &micron::MicronTransport::micronWbSegment,
                            this, &WidebandMonitorDialog::onMicronSegment, Qt::QueuedConnection);
        // Build 936: every pass's time in the status line.
        // Build 938: the RX1 pass in the status line.
        m_rx1StatsConn = connect(mt, &micron::MicronTransport::micronWbRx1Stats, this,
            [this](int parts, int ms, int lost, int timeouts) {
                if (!m_micron || !m_enabled)
                    return;
                m_status->setText(QStringLiteral(
                    "RX1 sweep: %1 parts in %2 ms (%3 ms per part); RX1 packets lost: %4; "
                    "parts taken again (no capture in 500 ms): %5")
                    .arg(parts).arg(ms).arg(parts > 0 ? ms / parts : 0).arg(lost).arg(timeouts));
            }, Qt::QueuedConnection);
        m_statsConn = connect(mt, &micron::MicronTransport::micronWbSweepStats, this,
            [this](int parts, int ms, int stale, int early, int restarts) {
                if (!m_micron || !m_enabled)
                    return;
                m_status->setText(QStringLiteral(
                    "Sweep: %1 parts in %2 ms (%3 ms per part); frames left out: %4 of other "
                    "settings, %5 too early; started again: %6")
                    .arg(parts).arg(ms).arg(parts > 0 ? ms / parts : 0)
                    .arg(stale).arg(early).arg(restarts));
            }, Qt::QueuedConnection);
    }
}

void WidebandMonitorDialog::applyMicronUi(bool micron)
{
    const bool changed = micron != m_micron;
    m_micron = micron;
    m_adcLabel->setVisible(!micron);
    m_adcCombo->setVisible(!micron);
    m_rateLabel->setVisible(!micron);
    m_rateCombo->setVisible(!micron);
    m_micronBox->setVisible(micron);
    applySourceUi();
    m_bypassBtn->setToolTip(micron
        ? QStringLiteral("Bypass the receive band-pass filters (UCP 38; off when the window closes)")
        : QStringLiteral("Bypass the receive band-pass filters of the ADC shown (off when the window closes)"));
    m_view->setNyquistHz(micron ? kMicronNyquistHz : kNyquistHz);
    if (changed) {
        m_mPow.clear();
        m_mDb.clear();
        m_mSegments = 0;
        m_avgPower.clear();
    }
    m_status->setText(micron
        ? QStringLiteral("Band scope sweep, 0 - 38.4 MHz in parts of 1536 kHz, 375 Hz bins (dBFS per bin); "
                         "the part shown is swept, the panadapter stands still. Wheel: zoom, drag (left or "
                         "right button): pan, double-click: tune the active receiver.")
        : QStringLiteral("Raw ADC spectrum, 0 - 61.44 MHz, 7.5 kHz bins (dBFS per bin). Wheel: zoom, "
                         "drag (left or right button): pan, double-click: tune the active receiver."));
}

void WidebandMonitorDialog::applySourceUi()
{
    // Build 938: the fields of the source chosen.
    const bool rx1 = m_sourceCombo->currentData().toInt() == 1;
    m_bs0Box->setVisible(m_micron && !rx1);
    m_rx1Box->setVisible(m_micron && rx1);
}

void WidebandMonitorDialog::onMicronSegment(const QList<float>& dbfs, double firstBinHz, double binHz,
                                            bool sweepEnd)
{
    if (!m_enabled || !m_micron || !(binHz > 0.0) || dbfs.isEmpty())
        return;
    const std::size_t total = std::size_t(std::lround(kMicronNyquistHz / binHz)) + 1;
    if (m_mPow.size() != total) {
        m_mPow.assign(total, -1.0f);
        m_mDb.assign(total, -200.0f);
    }
    // The window's Average: exponential, in power, per bin.
    const float alpha = 1.0f / float(std::max(1, m_avgSpin->value()));
    const long long idx0 = std::llround(firstBinHz / binHz);
    for (int k = 0; k < dbfs.size(); ++k) {
        const long long idx = idx0 + k;
        if (idx < 0 || idx >= static_cast<long long>(total))
            continue;
        const float pw = std::pow(10.0f, dbfs[k] / 10.0f);
        float& avg = m_mPow[std::size_t(idx)];
        avg = avg < 0.0f ? pw : avg + (pw - avg) * alpha;
        m_mDb[std::size_t(idx)] = 10.0f * std::log10(std::max(avg, 1e-20f));
    }
    // A waterfall row per sweep of the part shown.
    m_view->setTrace(m_mDb, binHz, sweepEnd);
    if (++m_mSegments == 1)
        qInfo() << "Wideband Monitor: first Micron band scope part," << dbfs.size() << "bins from"
                << firstBinHz / 1e6 << "MHz";
}

void WidebandMonitorDialog::pushEnable(bool on)
{
    m_enabled = on;
    if (!m_transport)
        return;
    if (m_micron) {
        // Build 938: one source at a time -- RX1 (the second receiver) or the
        // band scope sweep; the other one off.
        const bool rx1 = m_sourceCombo->currentData().toInt() == 1;
        const int flags = (m_rx1EchoBox->isChecked() ? 1 : 0) | (m_rx1InvertBox->isChecked() ? 2 : 0);
        QMetaObject::invokeMethod(m_transport.data(), "setMicronWbRx1", Qt::QueuedConnection,
                                  Q_ARG(bool, on && rx1), Q_ARG(double, m_view->viewLoHz()),
                                  Q_ARG(double, m_view->viewHiHz()),
                                  Q_ARG(int, m_rx1RateCombo->currentData().toInt()),
                                  Q_ARG(int, m_rx1FftCombo->currentData().toInt()),
                                  Q_ARG(int, m_rx1SettleSpin->value()), Q_ARG(int, m_rx1AvgSpin->value()),
                                  Q_ARG(int, m_rx1CutSpin->value()),
                                  Q_ARG(int, m_rx1UsbCombo->currentData().toInt()), Q_ARG(int, flags));
        // Build 934: the band scope sweep over the part shown.
        QMetaObject::invokeMethod(m_transport.data(), "setMicronSweepPanFeed", Qt::QueuedConnection,
                                  Q_ARG(bool, m_panFeedBox->isChecked()));   // build 936
        QMetaObject::invokeMethod(m_transport.data(), "setMicronSweep", Qt::QueuedConnection,
                                  Q_ARG(bool, on && !rx1), Q_ARG(double, m_view->viewLoHz()),
                                  Q_ARG(double, m_view->viewHiHz()),
                                  Q_ARG(int, m_periodCombo->currentData().toInt()),
                                  Q_ARG(int, m_skipSpin->value()), Q_ARG(int, m_settleSpin->value()),
                                  Q_ARG(int, m_framesSpin->value()), Q_ARG(int, m_cutSpin->value()));
        return;
    }
    const int mask = on ? (1 << m_adcCombo->currentData().toInt()) : 0;
    QMetaObject::invokeMethod(m_transport.data(), "setWideband", Qt::QueuedConnection,
                              Q_ARG(int, mask), Q_ARG(int, m_rateCombo->currentData().toInt()));
}

void WidebandMonitorDialog::showEvent(QShowEvent* event)
{
    PersistentDialog::showEvent(event);
    attachTransport();
    pushEnable(true);
}

void WidebandMonitorDialog::hideEvent(QHideEvent* event)
{
    pushEnable(false);
    // Build 683: closing the window ends the bypass; it opens off next time.
    if (m_bypassBtn && m_bypassBtn->isChecked()) {
        const QSignalBlocker block(m_bypassBtn);
        m_bypassBtn->setChecked(false);
    }
    pushBypass();
    PersistentDialog::hideEvent(event);
}

void WidebandMonitorDialog::onFrame(int adc, const QVector<float>& samples)
{
    if (m_framesLogged < 1) {
        ++m_framesLogged;
        qInfo() << "Wideband Monitor: first frame, ADC" << adc + 1 << "," << samples.size() << "samples";
    }
    if (!m_enabled || adc != m_adcCombo->currentData().toInt()
        || samples.size() < kFftSize)
        return;
    // Windowed, mean removed (DC offset of the converter).
    double mean = 0.0;
    for (int n = 0; n < kFftSize; ++n)
        mean += samples[n];
    mean /= kFftSize;
    for (int n = 0; n < kFftSize; ++n) {
        const int r = m_bitrev[std::size_t(n)];
        m_re[std::size_t(r)] = float((samples[n] - mean) * m_window[std::size_t(n)]);
        m_im[std::size_t(r)] = 0.0f;
    }
    // Iterative radix-2 FFT.
    for (int len = 2; len <= kFftSize; len <<= 1) {
        const double ang = -2.0 * kPi / len;
        const float wr = float(std::cos(ang)), wi = float(std::sin(ang));
        const int half = len >> 1;
        for (int i = 0; i < kFftSize; i += len) {
            float cr = 1.0f, ci = 0.0f;
            for (int j = 0; j < half; ++j) {
                const std::size_t a = std::size_t(i + j), b = std::size_t(i + j + half);
                const float tr = m_re[b] * cr - m_im[b] * ci;
                const float ti = m_re[b] * ci + m_im[b] * cr;
                m_re[b] = m_re[a] - tr;
                m_im[b] = m_im[a] - ti;
                m_re[a] += tr;
                m_im[a] += ti;
                const float ncr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = ncr;
            }
        }
    }
    // Power per bin, full-scale sine = 0 dBFS: |X| * 2 / sum(w).
    const float norm = 2.0f / m_windowSum;
    if (m_avgPower.size() != std::size_t(kBins))
        m_avgPower.assign(std::size_t(kBins), -1.0f);
    const float alpha = 1.0f / float(std::max(1, m_avgSpin->value()));
    m_db.resize(std::size_t(kBins));
    for (int k = 0; k < kBins; ++k) {
        const float mr = m_re[std::size_t(k)] * norm, mi = m_im[std::size_t(k)] * norm;
        const float pw = mr * mr + mi * mi;
        float& avg = m_avgPower[std::size_t(k)];
        avg = avg < 0.0f ? pw : avg + (pw - avg) * alpha;
        m_db[std::size_t(k)] = 10.0f * std::log10(std::max(avg, 1e-20f));
    }
    m_view->setFrame(m_db, kNyquistHz / (kBins - 1));
    if (++m_frames == 1)
        m_status->setText(QStringLiteral(
            "Raw ADC spectrum, 0 - 61.44 MHz, 7.5 kHz bins (dBFS per bin). Wheel: zoom, "
            "drag (left or right button): pan, double-click: tune the active receiver."));
}

} // namespace AetherSDR
