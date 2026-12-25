// The RTTY tuning scope: see RttyScopeWindow.h.
#include "gui/RttyScopeWindow.h"

#include "core/AppSettings.h"
#include "core/RttyDecoder.h"

#include <QCloseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr int kFftSize = 4096;
constexpr double kRate = 24000.0;
constexpr double kPi = 3.14159265358979323846;

// In-place radix-2 FFT (n a power of two).
void fftInPlace(std::vector<std::complex<float>>& a)
{
    const int n = static_cast<int>(a.size());
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (int len = 2; len <= n; len <<= 1) {
        const double ang = -2.0 * kPi / len;
        const std::complex<float> wl(static_cast<float>(std::cos(ang)), static_cast<float>(std::sin(ang)));
        for (int i = 0; i < n; i += len) {
            std::complex<float> w(1.0f, 0.0f);
            for (int k = 0; k < len / 2; ++k) {
                const std::complex<float> u = a[i + k];
                const std::complex<float> v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

}  // namespace

RttyScopeWindow::RttyScopeWindow(RttyDecoder* decoder, QWidget* parent)
    : QWidget(parent, Qt::Tool), m_decoder(decoder)
{
    setWindowTitle(QStringLiteral("RTTY tuning scope"));
    setMinimumSize(420, 180);
    resize(640, 240);
    setAttribute(Qt::WA_OpaquePaintEvent);
    const QByteArray geo = QByteArray::fromBase64(
        AppSettings::instance().value(QStringLiteral("RttyScopeGeometry"), QString()).toString().toLatin1());
    if (!geo.isEmpty())
        restoreGeometry(geo);
    m_window.resize(kFftSize);
    for (int i = 0; i < kFftSize; ++i)
        m_window[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * i / (kFftSize - 1)));
    m_fft.resize(kFftSize);
    m_timer = new QTimer(this);
    m_timer->setInterval(50);
    connect(m_timer, &QTimer::timeout, this, &RttyScopeWindow::tick);
}

RttyScopeWindow::~RttyScopeWindow()
{
    if (m_decoder)
        m_decoder->setScopeWanted(false);   // (MainWindow deletes this before its decoder)
}

void RttyScopeWindow::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (m_decoder)
        m_decoder->setScopeWanted(true);
    m_timer->start();
}

void RttyScopeWindow::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    if (m_decoder)
        m_decoder->setScopeWanted(false);
    m_timer->stop();
    saveGeometryNow();
}

void RttyScopeWindow::closeEvent(QCloseEvent* event)
{
    saveGeometryNow();
    event->accept();
}

void RttyScopeWindow::saveGeometryNow()
{
    auto& as = AppSettings::instance();
    as.setValue(QStringLiteral("RttyScopeGeometry"), QString::fromLatin1(saveGeometry().toBase64()));
    as.save();
}

void RttyScopeWindow::tick()
{
    if (!m_decoder)
        return;
    if (!m_decoder->isRunning() || !m_decoder->scopeSnapshot(kFftSize, m_audio, m_mark, m_space)
        || static_cast<int>(m_audio.size()) < kFftSize) {
        if (m_haveData) {
            m_haveData = false;
            update();
        }
        return;
    }
    for (int i = 0; i < kFftSize; ++i)
        m_fft[i] = std::complex<float>(m_audio[i] * m_window[i], 0.0f);
    fftInPlace(m_fft);
    const int bins = kFftSize / 2;
    if (static_cast<int>(m_db.size()) != bins)
        m_db.assign(bins, -140.0f);
    for (int k = 0; k < bins; ++k) {
        const float mag = std::abs(m_fft[k]) * (4.0f / kFftSize);   // Hann: x2 coherent gain
        const float db = 20.0f * std::log10(std::max(mag, 1e-7f));
        m_db[k] = 0.5f * m_db[k] + 0.5f * db;                        // a little averaging
    }
    m_haveData = true;
    update();
}

void RttyScopeWindow::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), QColor(12, 16, 22));
    p.setRenderHint(QPainter::Antialiasing, true);
    const QFont f = font();
    QFont small = f;
    small.setPointSizeF(std::max(7.0, f.pointSizeF() - 1.0));
    p.setFont(small);

    const int markHz = m_decoder ? m_decoder->markFreqHz() : 2125;
    const int shift = m_decoder ? m_decoder->shiftHz() : 170;
    const bool rev = m_decoder && m_decoder->reversePolarity();
    const int spaceHz = rev ? markHz + shift : markHz - shift;   // as RttyDecoder::recalcFilterCoeffs

    // The layout: the spectrum on the left, the XY square on the right.
    const int pad = 6;
    const int xySide = std::max(80, std::min(height() - 2 * pad, width() / 3));
    const QRect xy(width() - pad - xySide, (height() - xySide) / 2, xySide, xySide);
    const QRect sp(pad, pad, xy.left() - 2 * pad, height() - 2 * pad - 14);

    // ---- the spectrum ----
    p.setPen(QColor(60, 70, 85));
    p.drawRect(sp.adjusted(0, 0, -1, -1));
    const double centre = 0.5 * (markHz + spaceHz);
    const double span = std::max(600.0, 3.0 * shift);
    const double lo = std::max(0.0, centre - span / 2);
    const double hi = std::min(kRate / 2, centre + span / 2);
    auto xOf = [&sp, lo, hi](double hz) {
        return sp.left() + (hz - lo) / (hi - lo) * sp.width();
    };
    // the frequency grid: every 100 Hz, labelled every 200
    p.setPen(QColor(40, 48, 60));
    for (int hz = static_cast<int>(std::ceil(lo / 100.0)) * 100; hz <= hi; hz += 100) {
        const double x = xOf(hz);
        p.drawLine(QPointF(x, sp.top()), QPointF(x, sp.bottom()));
        if (hz % 200 == 0) {
            p.setPen(QColor(120, 130, 145));
            p.drawText(QPointF(x - 14, sp.bottom() + 12), QString::number(hz));
            p.setPen(QColor(40, 48, 60));
        }
    }
    if (m_haveData && !m_db.empty()) {
        const double binHz = kRate / kFftSize;
        const int k0 = std::max(0, static_cast<int>(lo / binHz));
        const int k1 = std::min(static_cast<int>(m_db.size()) - 1, static_cast<int>(hi / binHz) + 1);
        float top = -140.0f;
        for (int k = k0; k <= k1; ++k)
            top = std::max(top, m_db[k]);
        top += 3.0f;
        const float range = 60.0f;   // dB shown
        QPainterPath path;
        bool first = true;
        for (int k = k0; k <= k1; ++k) {
            const double x = xOf(k * binHz);
            const double v = std::clamp((top - m_db[k]) / range, 0.0f, 1.0f);
            const double y = sp.top() + v * sp.height();
            if (first) {
                path.moveTo(x, y);
                first = false;
            } else {
                path.lineTo(x, y);
            }
        }
        p.setPen(QPen(QColor(120, 220, 120), 1.2));
        p.drawPath(path);
    } else {
        p.setPen(QColor(140, 150, 165));
        p.drawText(sp, Qt::AlignCenter, QStringLiteral("No RTTY audio (the receiver in RTTY, the decoder on)"));
    }
    // the markers
    const auto marker = [&](double hz, const QColor& c, const QString& tag) {
        if (hz < lo || hz > hi)
            return;
        const double x = xOf(hz);
        p.setPen(QPen(c, 1.5, Qt::DashLine));
        p.drawLine(QPointF(x, sp.top()), QPointF(x, sp.bottom()));
        p.setPen(c);
        p.drawText(QPointF(x + 3, sp.top() + 12), tag);
    };
    marker(markHz, QColor(255, 200, 60), QStringLiteral("M %1").arg(markHz));
    marker(spaceHz, QColor(90, 170, 255), QStringLiteral("S %1").arg(spaceHz));

    // ---- the XY scope: mark across, space up ----
    p.setPen(QColor(60, 70, 85));
    p.drawRect(xy.adjusted(0, 0, -1, -1));
    p.setPen(QColor(40, 48, 60));
    p.drawLine(xy.center().x(), xy.top(), xy.center().x(), xy.bottom());
    p.drawLine(xy.left(), xy.center().y(), xy.right(), xy.center().y());
    p.setPen(QColor(255, 200, 60));
    p.drawText(QPointF(xy.right() - 12, xy.center().y() - 3), QStringLiteral("M"));
    p.setPen(QColor(90, 170, 255));
    p.drawText(QPointF(xy.center().x() + 3, xy.top() + 11), QStringLiteral("S"));
    if (m_haveData && !m_mark.empty()) {
        // about two bits (45.45 Bd: 1056 samples)
        const double baud = m_decoder ? std::max(10.0f, m_decoder->baudRate()) : 45.45;
        const int n = std::min(static_cast<int>(m_mark.size()), static_cast<int>(2.0 * kRate / baud));
        const int from = static_cast<int>(m_mark.size()) - n;
        float peak = 1e-6f;
        for (int i = from; i < static_cast<int>(m_mark.size()); ++i)
            peak = std::max(peak, std::max(std::abs(m_mark[i]), std::abs(m_space[i])));
        const double half = 0.46 * xySide;
        QPainterPath path;
        for (int i = from; i < static_cast<int>(m_mark.size()); ++i) {
            const double x = xy.center().x() + m_mark[i] / peak * half;
            const double y = xy.center().y() - m_space[i] / peak * half;
            if (i == from)
                path.moveTo(x, y);
            else
                path.lineTo(x, y);
        }
        p.setPen(QPen(QColor(120, 220, 120, 170), 1.0));
        p.drawPath(path);
    }
}

}  // namespace AetherSDR
