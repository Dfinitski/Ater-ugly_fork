#include "SMeterWidget.h"
#include "SMeterWidgetAccessible.h"
#include "core/LogManager.h"
#include "core/ThemeManager.h"

#include <QAccessible>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QSet>
#include <QtMath>
#include <QFontMetrics>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <optional>

namespace AetherSDR {

// Radios at or below this declared output get an arc scaled to their own limit
// instead of the 120 W one. Deliberately the SAME threshold the cross-needle
// already uses (CrossNeedleMeterGeometry::rangeMultiplierFor), so a QRP radio
// cannot end up with one gauge on a QRP scale and the other on a 120 W scale.
constexpr int kQrpMaxWatts = 20;

SMeterWidgetAccessible::SMeterWidgetAccessible(QWidget* widget)
    : QAccessibleWidget(widget, QAccessible::Indicator)
{
}

QString SMeterWidgetAccessible::text(QAccessible::Text textType) const
{
    const SMeterWidget* meter = qobject_cast<const SMeterWidget*>(widget());
    if (meter && textType == QAccessible::Value) {
        return meter->accessibleValueText();
    }
    return QAccessibleWidget::text(textType);
}

QAccessibleInterface* sMeterAccessibleFactory(const QString& key, QObject* object)
{
    if (key == QLatin1String("AetherSDR::SMeterWidget")) {
        return new SMeterWidgetAccessible(qobject_cast<QWidget*>(object));
    }
    return nullptr;
}

// --- Construction ------------------------------------------------------------

SMeterWidget::SMeterWidget(QWidget* parent)
    : QWidget(parent), m_geometry(SMeterGeometry::fallback())
{
    static bool s_accessibilityFactoryInstalled = false;
    if (!s_accessibilityFactoryInstalled) {
        s_accessibilityFactoryInstalled = true;
        QAccessible::installFactory(sMeterAccessibleFactory);
    }

    QString geometryError;
    const SMeterGeometry loadedGeometry = SMeterGeometry::loadResource(&geometryError);
    if (loadedGeometry.isValid()) {
        m_geometry = loadedGeometry;
    } else {
        qCWarning(lcMeters).noquote()
            << "SMeterWidget: using fallback geometry:" << geometryError;
    }

    QString themeError;
    m_faceThemes = AnalogMeterFaceThemeCatalog::loadResource(&themeError);
    if (!m_faceThemes.isValid()) {
        qCWarning(lcMeters).noquote()
            << "SMeterWidget: using fallback face themes:" << themeError;
        m_faceThemes = AnalogMeterFaceThemeCatalog::fallback();
    }

    const float minimumDbm = static_cast<float>(m_geometry.rxScale.minimumDbm);
    m_levelDbm = minimumDbm;
    m_peakDbm = minimumDbm;
    m_peakHoldDbm = minimumDbm;
    m_peakHoldDecayStartDbm = minimumDbm;

    setMinimumSize(minimumSizeHint());
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    setFocusPolicy(Qt::TabFocus);
    setProperty("faceTheme", faceThemeId());

    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() {
        if (m_faceTheme == AnalogMeterFaceTheme::AetherDefault) {
            m_backgroundCacheValid = false;
            update();
        }
    });

    m_needleFraction = dbmToFraction(m_levelDbm);
    m_targetNeedleFraction = m_needleFraction;
    m_radioSwrClock.start();
    m_needleAnimation.setTimerType(Qt::PreciseTimer);
    m_needleAnimation.setInterval(kNeedleAnimationIntervalMs);
    connect(&m_needleAnimation, &QTimer::timeout, this, &SMeterWidget::animateNeedle);

    m_accessibilityTimer.setSingleShot(true);
    m_accessibilityTimer.setInterval(kAccessibilityAnnouncementIntervalMs);
    connect(&m_accessibilityTimer, &QTimer::timeout,
            this, &SMeterWidget::publishAccessibleValue);

    // Peak hold decay: drops 0.5 dB every 50 ms after a new peak
    m_peakDecay.setInterval(50);
    connect(&m_peakDecay, &QTimer::timeout, this, [this]() {
        m_peakDbm -= 0.5f;
        if (m_peakDbm < m_levelDbm) {
            m_peakDbm = m_levelDbm;
            m_peakDecay.stop();
        }
        updateNeedleTarget();
        update();
        scheduleAccessibleValue();
    });

    // Hard reset peak hold every 10 seconds
    m_peakReset.setInterval(10000);
    m_peakReset.start();
    connect(&m_peakReset, &QTimer::timeout, this, [this]() {
        m_peakDbm = m_levelDbm;
        updateNeedleTarget();
        update();
        scheduleAccessibleValue();
    });
}

// --- Public interface --------------------------------------------------------

void SMeterWidget::setFloating(bool floating)
{
    setSizePolicy(floating ? QSizePolicy::Expanding : QSizePolicy::Preferred,
                  floating ? QSizePolicy::Expanding : QSizePolicy::Fixed);
    updateGeometry();
}

QString SMeterWidget::faceThemeId() const
{
    return analogMeterFaceThemeId(m_faceTheme);
}

QString SMeterWidget::accessibleValueText() const
{
    if (m_transmitting) {
        switch (m_txMode) {
        case TxMode::Power:
            return tr("Transmit power, %1 watts").arg(m_txPower, 0, 'f', 0);
        case TxMode::SWR:
            return tr("Transmit SWR, %1").arg(m_txSwr, 0, 'f', 1);
        case TxMode::Level:
            return tr("Transmit level, %1 dB").arg(m_micLevel, 0, 'f', 0);
        case TxMode::Compression:
            return tr("Transmit compression, %1 dB").arg(-m_compLevel, 0, 'f', 0);
        }
    }

    if (usesUnavailableRxMeter()) {
        return unavailableRxMeterLabel();
    }
    const float displayDbm =
        m_rxMode == RxMode::SMeterPeak ? m_peakDbm : m_levelDbm;
    if (m_relativeLevel) { return tr("Relative RF, %1 dBFS, uncalibrated").arg(displayDbm, 0, 'f', 0); }
    return tr("%1, %2 dBm")
        .arg(sUnitsTextFor(displayDbm))
        .arg(static_cast<int>(displayDbm));
}

void SMeterWidget::setPhotoVariant(int variant)
{
    variant = variant == 1 ? 1 : 0;
    if (m_photoVariant == variant)
        return;
    m_photoVariant = variant;
    update();
}

void SMeterWidget::setPhotoFace(bool on)
{
    if (m_photoFace == on)
        return;
    m_photoFace = on;
    // Build 818 (operator, 27.11): the photo has only the power scale, so
    // while it is on the meter always shows power when transmitting; the
    // TX Select choice is kept and comes back when the photo face is off.
    m_txMode = m_photoFace ? TxMode::Power : m_txModeSelected;
    updateNeedleTarget();
    update();
    scheduleAccessibleValue();
}

namespace {

// Build 811: the photo's own geometry (pixels of the 1774 x 887 photo).
// Build 812 (operator, 27.11: "the needle's centre is wrong -- find it on the
// original photo, with its needle"): the pivot is where the real needle
// turns -- on the line of the needle in the original picture (resting:
// x = 0.9188 y - 80.93) under the centre of the lamp window (a circle about
// x 885.5, y 1036, r 251), just below the picture. Checked twice: at rest
// the line crosses the Po 0 mark (131.8 deg) and runs left of S1, as on the
// photo; the scale's ticks point to within ~10 px of it. The needle's length
// is the real one (its tip on the original, 944 px). Not concentric with the
// arcs (they centre ~1100 px lower): the mark angles below are those of the
// lines from the pivot through each mark's point on its arc.
constexpr double kPhotoW = 1774.0, kPhotoH = 887.0;   // both pictures
struct AnglePoint { double value, deg; };
constexpr AnglePoint kSAngles[] = {     // dBm -> angle (deg, 90 = up)
    {-127.0, 132.58},                    // the rest
    {-121.0, 129.95}, {-115.0, 122.05}, {-109.0, 116.91}, {-103.0, 111.85},
    {-97.0, 106.66},  {-91.0, 101.61},  {-85.0, 96.36},   {-79.0, 91.19},
    {-73.0, 86.14},                      // S9
    {-63.0, 76.76},   {-53.0, 69.79},   {-43.0, 62.61},   {-33.0, 57.56},
    {-23.0, 51.54},   {-13.0, 46.53},    // S9+60
    {-3.0, 41.0},
};
constexpr AnglePoint kPoAngles[] = {    // per cent of the rated power -> angle
    {0.0, 131.79}, {10.0, 108.94}, {25.0, 89.27}, {50.0, 72.1}, {100.0, 56.05},
    {125.0, 46.76}, {150.0, 40.0},
};

// Build 816 (operator, 27.11): the light picture is the dark photo itself,
// recoloured (black -> old paper, the lit amber -> printing ink, red as it
// was; build 817: the lamp window from the operator's redrawn picture), so it
// shares the geometry above.

struct PhotoFace {
    const char* resource;
    double pivotX, pivotY, needleLen;
    const AnglePoint* s; int sCount;
    const AnglePoint* po; int poCount;
};
const PhotoFace kPhotoFaces[2] = {
    {":/meterfaces/vintage-s-meter.jpg", 885.5, 1051.9, 944.0,
     kSAngles, int(std::size(kSAngles)), kPoAngles, int(std::size(kPoAngles))},
    {":/meterfaces/vintage-s-meter-light.jpg", 885.5, 1051.9, 944.0,
     kSAngles, int(std::size(kSAngles)), kPoAngles, int(std::size(kPoAngles))},
};

double angleFor(const AnglePoint* table, int n, double v)
{
    if (v <= table[0].value)
        return table[0].deg;
    for (int i = 1; i < n; ++i) {
        if (v <= table[i].value) {
            const double t = (v - table[i - 1].value) / (table[i].value - table[i - 1].value);
            return table[i - 1].deg + (table[i].deg - table[i - 1].deg) * t;
        }
    }
    return table[n - 1].deg;
}

} // namespace

bool SMeterWidget::paintPhotoFace(QPainter& p)
{
    // TX readings other than power have no scale on the photo.
    if (m_transmitting && m_txMode != TxMode::Power)
        return false;
    const PhotoFace& face = kPhotoFaces[m_photoVariant == 1 ? 1 : 0];
    if (m_photoLoaded != m_photoVariant || m_photo.isNull()) {
        m_photo = QPixmap(QString::fromLatin1(face.resource));
        m_photoLoaded = m_photoVariant;
        m_photoScaledFor = QSize();   // rescale
        if (m_photo.isNull())
            return false;
    }
    // The photo, whole, centred (aspect kept), black around it.
    const QSizeF fit = QSizeF(kPhotoW, kPhotoH).scaled(QSizeF(size()), Qt::KeepAspectRatio);
    const QRectF target(QPointF((width() - fit.width()) / 2.0, (height() - fit.height()) / 2.0), fit);
    const qreal dpr = devicePixelRatioF();
    if (m_photoScaledFor != size() || !qFuzzyCompare(m_photoScaledDpr, dpr)) {
        m_photoScaled = m_photo.scaled((fit * dpr).toSize(), Qt::KeepAspectRatio,
                                       Qt::SmoothTransformation);
        m_photoScaled.setDevicePixelRatio(dpr);
        m_photoScaledFor = size();
        m_photoScaledDpr = dpr;
    }
    p.fillRect(rect(), Qt::black);
    p.drawPixmap(target.topLeft(), m_photoScaled);

    // The reading, from the animated needle fraction of the drawn face.
    double deg;
    if (m_transmitting) {
        const double watts = double(m_needleFraction) * m_powerScaleMax;
        const double rated = m_powerRedStart > 0.0f ? m_powerRedStart : m_powerScaleMax;
        deg = angleFor(face.po, face.poCount, rated > 0.0 ? watts / rated * 100.0 : 0.0);
    } else {
        double dbm;
        const double f = m_needleFraction;
        if (m_relativeLevel) {
            dbm = f * 120.0 - 120.0;
        } else {
            const auto& sc = m_geometry.rxScale;
            dbm = f <= sc.s9Fraction
                ? sc.minimumDbm + f / sc.s9Fraction * (sc.s9Dbm - sc.minimumDbm)
                : sc.s9Dbm + (f - sc.s9Fraction) / (1.0 - sc.s9Fraction)
                      * (sc.maximumDbm - sc.s9Dbm);
        }
        deg = angleFor(face.s, face.sCount, dbm);
    }

    // The needle: a thin bordeaux-red blade from the pivot, as on the
    // operator's reference meter -- the blade and a lighter core. Build 812:
    // no shadow (the operator: it looked bad).
    const double k = fit.width() / kPhotoW;
    const QPointF pivot = target.topLeft() + QPointF(face.pivotX, face.pivotY) * k;
    const double rad = qDegreesToRadians(deg);
    const QPointF dir(std::cos(rad), -std::sin(rad));
    const QPointF tip = pivot + dir * (face.needleLen * k);
    // Build 813 (operator, 27.11: "a bit thin, +50 %"): 10 -> 15 px of the
    // photo, not below 2.25 px (was 1.5).
    const double w = std::max(2.25, 15.0 * k);
    p.save();
    p.setClipRect(target);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(QColor(0x8e, 0x12, 0x24), w, Qt::SolidLine, Qt::FlatCap));
    p.drawLine(pivot, tip);
    p.setPen(QPen(QColor(0xc4, 0x2a, 0x3c, 190), std::max(0.6, w * 0.35), Qt::SolidLine,
                  Qt::FlatCap));
    p.drawLine(pivot, tip);
    p.restore();
    return true;
}

void SMeterWidget::setFaceTheme(AnalogMeterFaceTheme theme)
{
    if (m_faceTheme == theme) {
        return;
    }
    m_faceTheme = theme;
    m_backgroundCacheValid = false;
    setProperty("faceTheme", faceThemeId());
    update();
}

void SMeterWidget::setLevel(float dbm) // a11y-check: skip -- settled update is timer-throttled
{
    if (m_relativeLevel) {
        setAccessibleDescription(tr("Signal strength meter, shows S-units or TX power"));
    }
    m_relativeLevel = false;
    if (!m_peakReset.isActive()) { m_peakReset.start(); }
    m_receiveMeterReadingActive = false;
    updateReceiveLevel(dbm);
}

void SMeterWidget::updateReceiveLevel(float dbm)
{
    m_levelDbm = dbm;

    // Peak hold (existing needle/triangle behavior)
    if (dbm > m_peakDbm) {
        m_peakDbm = dbm;
        m_peakDecay.start();
    }

    // Configurable peak hold line
    if (m_peakHoldEnabled) {
        if (dbm > m_peakHoldDbm) {
            m_peakHoldDbm = dbm;
            m_peakHoldDecayStartDbm = dbm;
            m_peakHoldTimer.start();
            m_peakHoldTimerRunning = true;
        }
        updatePeakHoldValue();
    }

    updateNeedleTarget();

    if (!m_transmitting) {
        update();
        scheduleAccessibleValue();
    }
}

void SMeterWidget::setRelativeLevel(std::optional<float> dbfs, int receiverId, const QString& unavailableReason)
{
    const bool valid = unavailableReason.isEmpty() && dbfs && std::isfinite(*dbfs);
    if (m_relativeLevel && !m_relativeValid && !valid && receiverId == m_relativeReceiver
        && unavailableReason == m_relativeUnavailableReason) { return; }
    m_relativeUnavailableReason = unavailableReason;
    const bool reset = !m_relativeLevel || receiverId != m_relativeReceiver || !valid;
    const float value = valid ? *dbfs : -120.0f;
    if (reset) { m_peakDbm = value; m_peakHoldDbm = value; m_peakHoldTimerRunning = false; }
    setAccessibleDescription(unavailableReason.isEmpty()
        ? tr("Relative RF peak FFT bin in dBFS; uncalibrated, not dBm or audio level") : unavailableReason);
    m_relativeLevel = true; m_relativeValid = valid; m_relativeReceiver = receiverId;
    m_receiveMeterReadingActive = false;
    if (!valid) {
        m_levelDbm = value;
        m_needleFraction = m_targetNeedleFraction = 0;
        m_needleAnimation.stop(); m_peakDecay.stop(); m_peakReset.stop();
        update(); scheduleAccessibleValue();
        return;
    }
    if (!m_peakReset.isActive()) { m_peakReset.start(); }
    updateReceiveLevel(value);
}

void SMeterWidget::setReceiveMeterReading(
    const KiwiSdrProtocol::MeterReading& reading)
{
    if (m_relativeLevel) {
        setAccessibleDescription(tr("Signal strength meter, shows S-units or TX power"));
    }
    m_relativeLevel = false;
    if (!m_peakReset.isActive()) { m_peakReset.start(); }
    m_receiveMeterReading = reading;
    m_receiveMeterReadingActive = true;

    const bool hasDisplayDbm =
        (reading.capability == KiwiSdrProtocol::MeterCapability::CalibratedSndMeter
         || reading.capability == KiwiSdrProtocol::MeterCapability::Experimental)
        && reading.hasDbm;

    if (hasDisplayDbm) {
        m_levelDbm = reading.dbm;
        if (reading.dbm > m_peakDbm) {
            m_peakDbm = reading.dbm;
            m_peakDecay.start();
        }
        if (m_peakHoldEnabled && reading.dbm > m_peakHoldDbm) {
            m_peakHoldDbm = reading.dbm;
            m_peakHoldDecayStartDbm = reading.dbm;
            m_peakHoldTimer.start();
            m_peakHoldTimerRunning = true;
        }
    } else {
        const float minimumDbm = static_cast<float>(m_geometry.rxScale.minimumDbm);
        m_levelDbm = minimumDbm;
        m_peakDbm = minimumDbm;
        m_peakHoldDbm = minimumDbm;
        m_peakHoldDecayStartDbm = minimumDbm;
        m_peakHoldTimerRunning = false;
    }

    updateNeedleTarget();
    if (!m_transmitting) {
        update();
        scheduleAccessibleValue();
    }
}

void SMeterWidget::setShowSwrReadout(bool on)
{
    if (m_showSwrReadout == on)
        return;
    m_showSwrReadout = on;
    update();
}

void SMeterWidget::setSwrReadout(float swr, bool valid)
{
    // As the multi meter (AnanMultiMeterWidget::setTxMeters): below 1 or not
    // a number reads 1.
    const float v = (std::isfinite(swr) && swr >= 1.0f) ? swr : 1.0f;
    if (v == m_swrReadout && valid == m_swrReadoutValid)
        return;
    m_swrReadout = v;
    m_swrReadoutValid = valid;
    if (m_showSwrReadout && m_transmitting)
        update();
}

void SMeterWidget::setTxMeters(float fwdPower, float swr)
{
    m_txPower = fwdPower;
    m_txSwr = swr;
    m_radioSwrFilter.reset();
    setProperty("txSwr", m_txSwr);
    setProperty("txSwrSource", QStringLiteral("external"));
    setProperty("txSwrHeld", false);
    setProperty("txSwrPowerEnvelopeWatts", 0.0);
    setProperty("txSwrMinimumForwardWatts", 0.05);

    finishTxMeterUpdate();
}

void SMeterWidget::setRadioTxMeters(float fwdPower, float fwdPowerInstant, float swr)
{
    m_txPower = fwdPower;
    updateRadioSwr(fwdPowerInstant, swr, m_radioSwrClock.elapsed());

    finishTxMeterUpdate();
}

void SMeterWidget::finishTxMeterUpdate()
{
    updateNeedleTarget();

    // Repaint whenever TX power data arrives — either because moxChanged set
    // m_transmitting, or because RF power is flowing regardless (e.g. VOX,
    // hardware-keyed CW, or interlock race where setTransmitting arrives late).
    if (m_transmitting || m_txPower > 0.5f) {
        update();
    }
    if (m_transmitting) {
        scheduleAccessibleValue();
    }
}

void SMeterWidget::updateRadioSwr(
    float forwardPowerInstant, float swr, qint64 timestampMs)
{
    const RadioSwrValidityFilter::Result result =
        m_radioSwrFilter.update(
            forwardPowerInstant, swr, timestampMs,
            static_cast<float>(m_geometry.swrScale.maximum));
    m_txSwr = result.displayedSwr;

    setProperty("txSwr", m_txSwr);
    setProperty("txSwrRaw", swr);
    setProperty("txSwrForwardWatts", forwardPowerInstant);
    setProperty("txSwrPowerEnvelopeWatts", result.forwardEnvelopeWatts);
    setProperty("txSwrMinimumForwardWatts", result.minimumForwardWatts);
    setProperty("txSwrSource", QStringLiteral("radio"));
    setProperty("txSwrHeld", result.held);
}

void SMeterWidget::setMicMeters(float micLevel, float compLevel, float micPeak, float compPeak)
{
    Q_UNUSED(compLevel);
    m_micLevel = micLevel;   // MIC meter — live level, matches Phone/CW Level gauge
    m_micPeak  = micPeak;    // MICPEAK meter — stored for future peak-tick rendering
    // MeterModel normalizes COMPPEAK to a 0..25 dB compression amount.
    m_compLevel = qBound(0.0f, compPeak, 25.0f);

    updateNeedleTarget();

    if (m_transmitting && (m_txMode == TxMode::Level || m_txMode == TxMode::Compression)) {
        update();
        scheduleAccessibleValue();
    }
}

void SMeterWidget::setTransmitting(bool tx)
{
    // ANAN fork build 857: a new over starts from nothing -- not from a power
    // reading that arrived after the last unkey.
    if (tx && !m_transmitting) {
        m_txPower = 0.0f;
        m_txSwr = 1.0f;
        m_radioSwrFilter.reset();
    }
    m_transmitting = tx;
    setProperty("transmitting", tx);
    if (!tx) {
        // Clear TX values immediately on un-key so the RX reading becomes the
        // animation target as soon as transmit ends.
        m_txPower = 0.0f;
        m_txSwr   = 1.0f;
        m_radioSwrFilter.reset();
        setProperty("txSwr", m_txSwr);
        setProperty("txSwrHeld", false);
        setProperty("txSwrPowerEnvelopeWatts", 0.0);
        setProperty("txSwrMinimumForwardWatts", 0.05);
    }
    updateNeedleTarget();
    update();
    scheduleAccessibleValue();
}

void SMeterWidget::setTxMode(const QString& mode)
{
    if (mode == "Power")            m_txModeSelected = TxMode::Power;
    else if (mode == "SWR")         m_txModeSelected = TxMode::SWR;
    else if (mode == "Level")       m_txModeSelected = TxMode::Level;
    else if (mode == "Compression") m_txModeSelected = TxMode::Compression;
    // Build 818: the photo face shows power only.
    m_txMode = m_photoFace ? TxMode::Power : m_txModeSelected;
    setProperty("txMode", mode);
    updateNeedleTarget();
    update();
    scheduleAccessibleValue();
}

void SMeterWidget::setRxMode(const QString& mode)
{
    if (mode == "S-Meter") {
        m_rxMode = RxMode::SMeter;
        m_source = "S-Meter";
    } else {
        m_rxMode = RxMode::SMeterPeak;
        m_source = "S-Meter Peak";
    }
    updateNeedleTarget();
    update();
    scheduleAccessibleValue();
}

void SMeterWidget::updateNeedleTarget()
{
    updatePeakHoldValue();

    if (m_transmitting) {
        // ANAN-100D port (operator, 31.10): the radio's reading itself (no
        // hold, no smoothing of the values), but the needle travels between
        // the sparse readings -- fast up, slower down (animateNeedle()).
        m_targetNeedleFraction = txValueToFraction(currentTxValue());
        if (qAbs(m_targetNeedleFraction - m_needleFraction) <= kNeedleSnapEpsilon) {
            m_needleFraction = m_targetNeedleFraction;
            update();
            return;
        }
        if (!m_needleAnimation.isActive()) {
            m_needleElapsed.restart();
            m_needleAnimation.start();
        }
        return;
    } else if (usesUnavailableRxMeter()) {
        m_targetNeedleFraction = 0.0f;
    } else if (m_rxMode == RxMode::SMeterPeak) {
        m_targetNeedleFraction = dbmToFraction(m_peakDbm);
    } else {
        m_targetNeedleFraction = dbmToFraction(m_levelDbm);
    }

    const bool needleAtTarget = qAbs(m_targetNeedleFraction - m_needleFraction) <= kNeedleSnapEpsilon;
    if (needleAtTarget) {
        m_needleFraction = m_targetNeedleFraction;
    }

    const bool peakHoldAnimating = m_peakHoldEnabled
        && m_peakHoldTimerRunning
        && m_peakHoldTimer.elapsed() > m_peakHoldTimeMs
        && m_peakHoldDbm > m_levelDbm + 0.01f;

    if (needleAtTarget && !peakHoldAnimating) {
        if (m_needleAnimation.isActive()) {
            m_needleAnimation.stop();
        }
        return;
    }

    if (!m_needleAnimation.isActive()) {
        m_needleElapsed.restart();
        m_needleAnimation.start();
    }
}

void SMeterWidget::animateNeedle()
{
    const qint64 elapsedMs = m_needleElapsed.restart();
    if (elapsedMs <= 0) {
        return;
    }

    updatePeakHoldValue();

    const float delta = m_targetNeedleFraction - m_needleFraction;
    const float elapsedSeconds = static_cast<float>(elapsedMs) / 1000.0f;
    // ANAN-100D port: transmit -- 30 ms up, 200 ms down: smooth between the
    // radio's readings without lagging behind the modulation.
    constexpr float kTxNeedleAttackSeconds = 0.030f;
    constexpr float kTxNeedleReleaseSeconds = 0.200f;
    const float timeConstant = m_transmitting
        ? ((delta >= 0.0f) ? kTxNeedleAttackSeconds : kTxNeedleReleaseSeconds)
        : ((delta >= 0.0f) ? kNeedleAttackTimeSeconds : kNeedleReleaseTimeSeconds);
    const float alpha = 1.0f - std::exp(-elapsedSeconds / timeConstant);
    const bool needleAtTarget = qAbs(delta) <= kNeedleSnapEpsilon;
    if (needleAtTarget) {
        m_needleFraction = m_targetNeedleFraction;
    } else {
        m_needleFraction += delta * alpha;
    }

    const bool peakHoldAnimating = m_peakHoldEnabled
        && m_peakHoldTimerRunning
        && m_peakHoldTimer.elapsed() > m_peakHoldTimeMs
        && m_peakHoldDbm > m_levelDbm + 0.01f;

    const bool settled = needleAtTarget && !peakHoldAnimating;
    if (settled) {
        m_needleAnimation.stop();
    }

    update();
}

bool SMeterWidget::usesUnavailableRxMeter() const
{
    if (m_relativeLevel) { return !m_relativeValid; }
    return m_receiveMeterReadingActive
        && !(m_receiveMeterReading.valid
            && (m_receiveMeterReading.capability
                    == KiwiSdrProtocol::MeterCapability::CalibratedSndMeter
                || m_receiveMeterReading.capability
                    == KiwiSdrProtocol::MeterCapability::Experimental)
            && m_receiveMeterReading.hasDbm);
}

QString SMeterWidget::unavailableRxMeterLabel() const
{
    if (m_relativeLevel) { return m_relativeUnavailableReason.isEmpty()
        ? tr("Relative RF — unavailable") : m_relativeUnavailableReason; }
    if (!m_receiveMeterReadingActive) {
        return QStringLiteral("Meter unavailable");
    }
    if (m_receiveMeterReading.capability
        == KiwiSdrProtocol::MeterCapability::RawSndMeter) {
        return QStringLiteral("Raw S-meter");
    }
    return QStringLiteral("Meter unavailable");
}

void SMeterWidget::scheduleAccessibleValue()
{
    // Meter streams can update tens of times per second. Publish at most one
    // current value per interval instead of turning a focused screen reader
    // into a sample-by-sample audio stream. The timeout always reads current
    // widget state, so a burst collapses to its latest RX/TX value or mode.
    if (hasFocus() && QAccessible::isActive() && !m_accessibilityTimer.isActive()) {
        m_accessibilityTimer.start();
    }
}

void SMeterWidget::publishAccessibleValue()
{
    if (!hasFocus() || !QAccessible::isActive()) {
        return;
    }

    const QString value = accessibleValueText();
    if (value == m_lastAccessibleValue) {
        return;
    }
    m_lastAccessibleValue = value;
    QAccessibleValueChangeEvent event(this, value);
    QAccessible::updateAccessibility(&event);
}

void SMeterWidget::updatePeakHoldValue()
{
    if (!m_peakHoldEnabled || !m_peakHoldTimerRunning) {
        return;
    }

    const qint64 elapsedMs = m_peakHoldTimer.elapsed();
    if (elapsedMs <= m_peakHoldTimeMs) {
        return;
    }

    const float decayElapsedSeconds =
        static_cast<float>(elapsedMs - m_peakHoldTimeMs) / 1000.0f;
    m_peakHoldDbm = m_peakHoldDecayStartDbm - (m_peakDecayDbPerSec * decayElapsedSeconds);
    if (m_peakHoldDbm <= m_levelDbm) {
        m_peakHoldDbm = m_levelDbm;
    }
}

QString SMeterWidget::sUnitsText() const
{
    return sUnitsTextFor(m_levelDbm);
}

QString SMeterWidget::sUnitsTextFor(float dbm) const
{
    if (m_relativeLevel) { return tr("Relative RF"); }
    const SMeterGeometry::RxScale& scale = m_geometry.rxScale;
    // ANAN fork build 580 (operator, 21.11: at -117 dBm the needle meter
    // read S2, SmartMTR S1): the S unit REACHED -- floor, not round. S1 is
    // -121 .. -115.01 dBm, so -117 dBm is S1 (+4 dB). Above S9 the overshoot
    // is shown once it rounds to +1 dB or more. Same rule as SmartMTR
    // (SmartMtrWidget::extremeSUnit).
    if (dbm <= scale.minimumDbm) {
        return QStringLiteral("S0");
    }
    const int over = qRound(dbm - scale.s9Dbm);
    if (over >= 1)
        return QStringLiteral("S9+%1").arg(over);
    const int s = static_cast<int>(std::floor((dbm - scale.minimumDbm) / scale.dbPerSUnit));
    return QStringLiteral("S%1").arg(qBound(0, s, 9));
}

// --- Mapping -----------------------------------------------------------------

float SMeterWidget::dbmToFraction(float dbm) const
{
    if (m_relativeLevel) { return std::clamp((dbm + 120.0f) / 120.0f, 0.0f, 1.0f); }
    return static_cast<float>(m_geometry.rxFraction(dbm));
}

float SMeterWidget::txValueToFraction(float value) const
{
    switch (m_txMode) {
    case TxMode::Power:
        return qBound(0.0f, value / m_powerScaleMax, 1.0f);
    case TxMode::SWR:
        return static_cast<float>(m_geometry.scaleFraction(m_geometry.swrScale, value));
    case TxMode::Level:
        return static_cast<float>(m_geometry.scaleFraction(m_geometry.levelScale, value));
    case TxMode::Compression:
        return static_cast<float>(m_geometry.scaleFraction(m_geometry.compressionScale, value));
    }
    return 0.0f;
}

float SMeterWidget::currentTxValue() const
{
    switch (m_txMode) {
    case TxMode::Power:       return m_txPower;
    case TxMode::SWR:         return m_txSwr;
    case TxMode::Level:       return m_micLevel;
    case TxMode::Compression: return m_compLevel;
    }
    return 0.0f;
}

// --- Paint -------------------------------------------------------------------

void SMeterWidget::rebuildBackgroundLayer()
{
    const qreal dpr = devicePixelRatioF();
    const QSize pixelSize(qMax(1, qRound(width() * dpr)),
                          qMax(1, qRound(height() * dpr)));
    m_backgroundLayer = QPixmap(pixelSize);
    m_backgroundLayer.setDevicePixelRatio(dpr);
    m_backgroundLayer.fill(Qt::transparent);

    QPainter painter(&m_backgroundLayer);
    painter.setRenderHint(QPainter::Antialiasing);
    if (m_faceTheme == AnalogMeterFaceTheme::AetherDefault) {
        painter.fillRect(QRectF(QPointF(0.0, 0.0), QSizeF(size())),
                         QColor(0x0f, 0x0f, 0x1a));
    } else {
        m_faceThemes.drawBackground(
            painter, QRectF(QPointF(0.0, 0.0), QSizeF(size())), m_faceTheme);
    }

    m_backgroundCacheSize = size();
    m_backgroundCacheDpr = dpr;
    m_backgroundCacheTheme = m_faceTheme;
    m_backgroundCacheValid = true;
}

void SMeterWidget::drawPhysicalNeedle(
    QPainter& painter, const QPointF& pivot, const QPointF& tip,
    const QSizeF& faceSize,
    const AnalogMeterFaceThemeCatalog::Palette& palette) const
{
    const QPointF movement = tip - pivot;
    const double length = std::hypot(movement.x(), movement.y());
    if (!(length > 0.0)) {
        return;
    }

    const QPointF direction = movement / length;
    QPointF normal(-direction.y(), direction.x());
    if (QPointF::dotProduct(normal, QPointF(-1.0, -1.0)) < 0.0) {
        normal = -normal;
    }
    const double materialScale = std::max(
        0.65, std::min(faceSize.width() / 280.0, faceSize.height() / 140.0));
    const double bodyWidth = m_geometry.needle.lineWidthPixels * materialScale;
    const double taperLength = 5.0 * materialScale;
    const QPointF taperBase = tip - direction * taperLength;
    const QPointF contactOffset = m_geometry.needle.shadowOffset * materialScale;
    const QPointF softOffset = QPointF(2.2, 2.8) * materialScale;

    painter.setPen(QPen(palette.needleSoftShadow, bodyWidth * 3.0,
                        Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(pivot + softOffset, tip + softOffset);
    painter.setPen(QPen(palette.needleShadow, bodyWidth * 1.8,
                        Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(pivot + contactOffset, tip + contactOffset);

    painter.setPen(QPen(palette.needle, bodyWidth,
                        Qt::SolidLine, Qt::FlatCap));
    painter.drawLine(pivot, taperBase);
    QPainterPath taperedTip;
    taperedTip.moveTo(tip);
    taperedTip.lineTo(taperBase + normal * bodyWidth * 0.5);
    taperedTip.lineTo(taperBase - normal * bodyWidth * 0.5);
    taperedTip.closeSubpath();
    painter.setPen(Qt::NoPen);
    painter.setBrush(palette.needle);
    painter.drawPath(taperedTip);

    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(palette.needleEdge, qMax(0.55, bodyWidth * 0.34),
                        Qt::SolidLine, Qt::FlatCap));
    painter.drawLine(pivot - normal * bodyWidth * 0.34,
                     taperBase - normal * bodyWidth * 0.34);
    painter.setPen(QPen(palette.needleHighlight, qMax(0.45, bodyWidth * 0.27),
                        Qt::SolidLine, Qt::FlatCap));
    painter.drawLine(pivot + normal * bodyWidth * 0.27,
                     taperBase + normal * bodyWidth * 0.27);
}

void SMeterWidget::drawPhysicalMask(
    QPainter& painter, const QRectF& face,
    const AnalogMeterFaceThemeCatalog::Palette& palette) const
{
    painter.setPen(Qt::NoPen);
    painter.setBrush(palette.maskFill);
    painter.drawPath(m_faceThemes.lowerMaskPath(face));

    const QVector<QPointF> boundary = m_faceThemes.lowerMaskBoundary(face);
    const double scale = std::max(
        0.75, std::min(face.width() / 280.0, face.height() / 140.0));
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(palette.maskEdge,
                        m_geometry.pivot.rimWidthPixels * scale,
                        Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPolyline(QPolygonF(boundary));
}

void SMeterWidget::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (m_photoFace && paintPhotoFace(p))   // build 811
        return;

    const int w = width();
    const int h = height();

    const qreal dpr = devicePixelRatioF();
    if (!m_backgroundCacheValid || m_backgroundCacheSize != size()
        || !qFuzzyCompare(m_backgroundCacheDpr, dpr)
        || m_backgroundCacheTheme != m_faceTheme) {
        rebuildBackgroundLayer();
    }
    p.drawPixmap(0, 0, m_backgroundLayer);

    const bool physicalTheme = m_faceTheme != AnalogMeterFaceTheme::AetherDefault;
    const AnalogMeterFaceThemeCatalog::Palette* physicalPalette =
        physicalTheme ? &m_faceThemes.palette(m_faceTheme) : nullptr;
    const QColor rxNormal = physicalTheme ? physicalPalette->text
                                          : QColor(0xc8, 0xd8, 0xe8);
    const QColor warning = physicalTheme ? physicalPalette->scaleCalibration
                                         : QColor(0xff, 0x44, 0x44);
    const QColor txNormal = physicalTheme ? physicalPalette->scaleInner
                                          : QColor(0x00, 0x80, 0xd0);
    const QColor tickNormal = physicalTheme ? physicalPalette->majorTick
                                            : QColor(0xc8, 0xd8, 0xe8);

    // -- Arc geometry ---------------------------------------------------------
    // Large radius with center far below widget -> shallow ~70 deg arc segment.
    const SMeterGeometry::Layout layout = m_geometry.layoutFor(QSizeF(w, h));
    const QRectF face = layout.viewport;
    const double faceLeft = face.left();
    const double faceRight = face.right();
    const double faceTop = face.top();
    const double faceBottom = face.bottom();
    const double faceCenterX = face.center().x();
    p.setClipRect(face);
    const float cx = static_cast<float>(layout.centerX);
    const float radius = static_cast<float>(layout.radius);
    const float cy = static_cast<float>(layout.centerY);
    const float needleCy = static_cast<float>(layout.needlePivotY);

    // QPainter arc endpoints remain in degrees; moving elements use radians.
    const float arcStartDeg = static_cast<float>(m_geometry.arc.startDegrees);
    const float arcEndDeg = static_cast<float>(m_geometry.arc.endDegrees);
    const bool unavailableRxScale = usesUnavailableRxMeter();
    const bool calibratedRxScale = !unavailableRxScale;

    // fraction 0.0 -> left end, fraction 1.0 -> right end
    auto fractionToAngle = [&](float frac) -> float {
        return static_cast<float>(m_geometry.fractionToRadians(frac));
    };

    // -- Draw colored outer arc (RX scale) ------------------------------------
    {
        const QRectF outerArc(cx - radius, cy - radius, radius * 2, radius * 2);
        // RX face always uses the existing Flex-style S scale. Uncalibrated
        // Kiwi fallback readings do not move the needle or show fake dBm.
        const float s9Deg = qRadiansToDegrees(
            fractionToAngle(static_cast<float>(m_geometry.rxScale.s9Fraction)));

        QPen whitePen(rxNormal, m_geometry.arc.lineWidthPixels);
        p.setPen(whitePen);
        p.drawArc(outerArc,
                  static_cast<int>(s9Deg * 16),
                  static_cast<int>((arcEndDeg - s9Deg) * 16));

        QPen redPen(warning, m_geometry.arc.lineWidthPixels);
        p.setPen(redPen);
        p.drawArc(outerArc,
                  static_cast<int>(arcStartDeg * 16),
                  static_cast<int>((s9Deg - arcStartDeg) * 16));
    }

    // -- Draw colored inner arc (TX scale) -- 6px gap -------------------------
    const float arcGap = static_cast<float>(m_geometry.arc.innerGapPixels);
    const QColor blueColor = txNormal;
    const QColor redColor = warning;
    {
        const float innerR = radius - arcGap;
        const QRectF innerArc(cx - innerR, cy - innerR, innerR * 2, innerR * 2);

        // Determine where the arc color splits (fraction where red begins)
        float redFrac = -1.0f;  // -1 = no red zone
        switch (m_txMode) {
        case TxMode::Power:       redFrac = m_powerRedStart / m_powerScaleMax; break;
        case TxMode::SWR:
            redFrac = static_cast<float>(m_geometry.scaleFraction(
                m_geometry.swrScale, m_geometry.swrScale.warningStart));
            break;
        case TxMode::Level:
            redFrac = static_cast<float>(m_geometry.scaleFraction(
                m_geometry.levelScale, m_geometry.levelScale.warningStart));
            break;
        case TxMode::Compression: redFrac = -1.0f; break; // all blue
        }

        if (redFrac < 0.0f) {
            // Entire arc is blue
            p.setPen(QPen(blueColor, m_geometry.arc.lineWidthPixels));
            p.drawArc(innerArc,
                      static_cast<int>(arcStartDeg * 16),
                      static_cast<int>((arcEndDeg - arcStartDeg) * 16));
        } else {
            const float splitDeg = qRadiansToDegrees(fractionToAngle(redFrac));
            p.setPen(QPen(blueColor, m_geometry.arc.lineWidthPixels));
            p.drawArc(innerArc,
                      static_cast<int>(splitDeg * 16),
                      static_cast<int>((arcEndDeg - splitDeg) * 16));
            p.setPen(QPen(redColor, m_geometry.arc.lineWidthPixels));
            p.drawArc(innerArc,
                      static_cast<int>(arcStartDeg * 16),
                      static_cast<int>((splitDeg - arcStartDeg) * 16));
        }
    }

    // -- Tick drawing helpers -------------------------------------------------
    QFont tickFont = font();
    tickFont.setPixelSize(layout.tickFontPixels);
    tickFont.setBold(m_geometry.tickStyle.bold);
    p.setFont(tickFont);
    const QFontMetrics tfm(tickFont);

    // Outside tick (RX): extends outward from the arc, label above
    auto drawOutsideTick = [&](float frac, const QString& label, const QColor& color,
                               bool showLabel) {
        const SMeterGeometry::MovementRay ray =
            m_geometry.movementRayFor(QSizeF(w, h), frac);
        const double arcX = ray.scalePoint.x();
        const double arcY = ray.scalePoint.y();
        const double ux = ray.direction.x();
        const double uy = ray.direction.y();

        const QPointF inner(arcX + m_geometry.tickStyle.startOffsetPixels * ux,
                            arcY + m_geometry.tickStyle.startOffsetPixels * uy);
        const QPointF outer(arcX + m_geometry.tickStyle.endOffsetPixels * ux,
                            arcY + m_geometry.tickStyle.endOffsetPixels * uy);

        p.setPen(QPen(color, m_geometry.tickStyle.lineWidthPixels));
        p.drawLine(inner, outer);

        if (showLabel) {
            const QPointF labelPt(arcX + m_geometry.tickStyle.labelOffsetPixels * ux,
                                   arcY + m_geometry.tickStyle.labelOffsetPixels * uy);
            const int tw = tfm.horizontalAdvance(label);
            p.setPen(color);
            p.drawText(QPointF(labelPt.x() - tw / 2.0,
                               labelPt.y() + tfm.ascent() / 2.0), label);
        }
    };

    // Inside tick (TX): extends inward from the inner colored arc
    const float innerArcR = radius - arcGap;
    auto drawInsideTick = [&](float frac, const QString& label,
                              const QColor& tickColor, const QColor& labelColor,
                              bool showLabel) {
        const SMeterGeometry::MovementRay ray =
            m_geometry.movementRayFor(QSizeF(w, h), frac);
        const std::optional<QPointF> innerArcPoint =
            m_geometry.movementRayCircleIntersection(QSizeF(w, h), frac, innerArcR);
        if (!innerArcPoint) {
            return;
        }
        const double iArcX = innerArcPoint->x();
        const double iArcY = innerArcPoint->y();
        const double ux = ray.direction.x();
        const double uy = ray.direction.y();

        const QPointF outer(iArcX - m_geometry.tickStyle.startOffsetPixels * ux,
                            iArcY - m_geometry.tickStyle.startOffsetPixels * uy);
        const QPointF inner(iArcX - m_geometry.tickStyle.endOffsetPixels * ux,
                            iArcY - m_geometry.tickStyle.endOffsetPixels * uy);

        p.setPen(QPen(tickColor, m_geometry.tickStyle.lineWidthPixels));
        p.drawLine(inner, outer);

        if (showLabel) {
            const QPointF labelPt(iArcX - m_geometry.tickStyle.labelOffsetPixels * ux,
                                   iArcY - m_geometry.tickStyle.labelOffsetPixels * uy);
            const int tw = tfm.horizontalAdvance(label);
            p.setPen(labelColor);
            p.drawText(QPointF(labelPt.x() - tw / 2.0,
                               labelPt.y() + tfm.ascent() / 2.0), label);
        }
    };

    const QColor whiteColor = tickNormal;
    const QColor labelColor = physicalTheme ? physicalPalette->text : whiteColor;

    // -- Outside ticks (RX) ---------------------------------------------------
    if (m_relativeLevel) {
        for (int db = -120; db <= 0; db += 20) {
            drawOutsideTick((db + 120.0f) / 120.0f, QString::number(db), whiteColor, true);
        }
    } else {
        for (const SMeterGeometry::Tick& tick : m_geometry.rxScale.ticks) {
            const QColor& color = (tick.value > m_geometry.rxScale.s9Dbm) ? redColor : whiteColor;
            drawOutsideTick(dbmToFraction(static_cast<float>(tick.value)), tick.label, color, true);
        }
    }

    // -- Inside ticks (TX): scale depends on TX mode --------------------------
    switch (m_txMode) {
    case TxMode::Power: {
        // Dynamic scale based on m_powerScaleMax
        int maxW = static_cast<int>(m_powerScaleMax);
        int redW = static_cast<int>(m_powerRedStart);
        const SMeterGeometry::PowerTickPolicy& policy =
            m_geometry.powerTickPolicy(m_powerScaleMax);
        const int tickStep = policy.tickStepWatts;
        const int labelStep = m_powerLabelStepOverride > 0 ? m_powerLabelStepOverride
                                                           : policy.labelStepWatts;   // build 578
        for (int w = 0; w <= maxW; w += tickStep) {
            const float frac = static_cast<float>(w) / m_powerScaleMax;
            const QColor& tc = (w >= redW) ? redColor : blueColor;
            const QColor& lc = (w >= redW) ? redColor : labelColor;
            bool isLabeled = (w % labelStep == 0) || w == maxW || w == redW;
            QString label = (w >= 1000) ? QString("%1k").arg(w / 1000.0f, 0, 'f', (w % 1000) ? 1 : 0)
                                        : QString::number(w);
            drawInsideTick(frac, label, tc, lc, isLabeled);
        }
        break;
    }
    case TxMode::SWR: {
        for (const SMeterGeometry::Tick& tick : m_geometry.swrScale.ticks) {
            const float frac = static_cast<float>(
                m_geometry.scaleFraction(m_geometry.swrScale, tick.value));
            const bool red = m_geometry.swrScale.hasWarning
                && tick.value >= m_geometry.swrScale.warningStart;
            const QColor& tc = red ? redColor : blueColor;
            const QColor& lc = red ? redColor : labelColor;
            drawInsideTick(frac, tick.label, tc, lc, true);
        }
        break;
    }
    case TxMode::Level: {
        for (const SMeterGeometry::Tick& tick : m_geometry.levelScale.ticks) {
            const float frac = static_cast<float>(
                m_geometry.scaleFraction(m_geometry.levelScale, tick.value));
            const bool red = m_geometry.levelScale.hasWarning
                && tick.value >= m_geometry.levelScale.warningStart;
            const QColor& tc = red ? redColor : blueColor;
            const QColor& lc = red ? redColor : labelColor;
            drawInsideTick(frac, tick.label, tc, lc, true);
        }
        break;
    }
    case TxMode::Compression: {
        for (const SMeterGeometry::Tick& tick : m_geometry.compressionScale.ticks) {
            const float frac = static_cast<float>(
                m_geometry.scaleFraction(m_geometry.compressionScale, tick.value));
            drawInsideTick(frac, tick.label, blueColor, labelColor, true);
        }
        break;
    }
    }

    // Pivot cover radius — shared by the backlight glow and the cover itself.
    const float pivotCoverR = static_cast<float>(layout.pivotRadius);

    // -- Pivot backlight glow -------------------------------------------------
    // A warm radial glow behind the pivot, as if a lamp sits behind the mask.
    // Drawn before the needle/cover; the cover masks the bright centre, leaving
    // a soft halo spilling out from behind the moulding.
    if (!physicalTheme) {
        const float glowR = pivotCoverR * static_cast<float>(m_geometry.pivot.glowRadiusFactor);
        const float edge = pivotCoverR / glowR;
        const float mid = edge + (1.0f - edge)
            * static_cast<float>(m_geometry.pivot.glowMiddleFactor);
        QColor glowColor =
            ThemeManager::instance().color(QStringLiteral("color.meter.pivot.glow"));
        auto glowAlpha = [&glowColor](int a) {
            QColor c = glowColor;
            c.setAlpha(a);
            return c;
        };
        QRadialGradient glow(QPointF(cx, faceBottom), glowR,
                             QPointF(cx, faceBottom));
        glow.setColorAt(0.0f, glowAlpha(m_geometry.pivot.glowCenterAlpha));
        glow.setColorAt(edge, glowAlpha(m_geometry.pivot.glowCenterAlpha));
        glow.setColorAt(mid, glowAlpha(m_geometry.pivot.glowMiddleAlpha));
        glow.setColorAt(1.0f,  glowAlpha(0));
        p.setPen(Qt::NoPen);
        p.setBrush(glow);
        p.drawChord(QRectF(cx - glowR, faceBottom - glowR,
                          glowR * 2.0f, glowR * 2.0f),
                    0, 180 * 16);
    }

    // -- Draw needle ----------------------------------------------------------
    // Needle originates from needleCy (just below widget) rather than the
    // arc center, so the pivot is barely out of frame.
    // When transmitting, needle tracks the selected TX meter instead of RX.
    {
        const QPointF tip = m_geometry.needleTip(QSizeF(w, h), m_needleFraction);
        const QPointF pivot(cx, needleCy);
        if (physicalTheme) {
            drawPhysicalNeedle(p, pivot, tip, face.size(), *physicalPalette);
        } else {
            // Preserve the established Aether-default needle exactly.
            p.setPen(QPen(QColor(0, 0, 0, 80), m_geometry.needle.shadowWidthPixels));
            p.drawLine(pivot + m_geometry.needle.shadowOffset,
                       tip + m_geometry.needle.shadowOffset);
            p.setPen(QPen(QColor(0xff, 0xff, 0xff), m_geometry.needle.lineWidthPixels));
            p.drawLine(pivot, tip);
        }
    }

    // -- Needle pivot cover ---------------------------------------------------
    // A filled half-disc at the bottom-centre hides where the needle pivots,
    // like the moulded bump on a classic analog VU meter. Drawn after the
    // needle so it masks the base; the needle appears to emerge from under it.
    if (physicalTheme) {
        drawPhysicalMask(p, face, *physicalPalette);
    } else {
        const float coverR = pivotCoverR;
        const QRectF coverRect(cx - coverR, faceBottom - coverR,
                               coverR * 2.0f, coverR * 2.0f);
        p.setPen(Qt::NoPen);
        p.setBrush(ThemeManager::instance().color(
            QStringLiteral("color.meter.pivot.fill")));   // moulding
        p.drawChord(coverRect, 0, 180 * 16);              // upper half-disc (flat edge at bottom)
        // Subtle glossy rim along the curved top edge.
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(ThemeManager::instance().color(
            QStringLiteral("color.meter.pivot.rim")), m_geometry.pivot.rimWidthPixels));
        p.drawArc(coverRect, 0, 180 * 16);
    }

    // Draw peak marker (small triangle) — only in RX S-Meter Peak mode
    if (!m_transmitting && calibratedRxScale && m_rxMode == RxMode::SMeterPeak
        && m_peakDbm > m_levelDbm + m_geometry.peakMarker.minimumLeadDb) {
        const float frac = dbmToFraction(m_peakDbm);
        const float markerR = radius - static_cast<float>(m_geometry.peakMarker.radiusInsetPixels);
        const SMeterGeometry::MovementRay ray =
            m_geometry.movementRayFor(QSizeF(w, h), frac);
        const std::optional<QPointF> markerPoint =
            m_geometry.movementRayCircleIntersection(QSizeF(w, h), frac, markerR);
        if (markerPoint) {
            p.setPen(Qt::NoPen);
            p.setBrush(physicalTheme ? physicalPalette->scaleCalibration
                                     : QColor(0xff, 0xaa, 0x00));
            const QPointF perpendicular(-ray.direction.y(), ray.direction.x());
            const float halfWidth = static_cast<float>(m_geometry.peakMarker.halfWidthPixels);
            const float markerLength = static_cast<float>(m_geometry.peakMarker.lengthPixels);
            QPainterPath tri;
            tri.moveTo(*markerPoint);
            tri.lineTo(*markerPoint - markerLength * ray.direction + halfWidth * perpendicular);
            tri.lineTo(*markerPoint - markerLength * ray.direction - halfWidth * perpendicular);
            tri.closeSubpath();
            p.drawPath(tri);
        }
    }

    // -- Draw peak hold line (configurable overlay, independent of RX mode) ---
    if (m_peakHoldEnabled && !m_transmitting && calibratedRxScale
        && m_peakHoldDbm > m_geometry.rxScale.minimumDbm
            + m_geometry.peakHold.visibleAboveMinimumDb) {
        float frac = dbmToFraction(m_peakHoldDbm);
        if (m_peakHoldDbm <= m_levelDbm + 0.01f) {
            frac = m_needleFraction;
        } else {
            frac = qMax(frac, m_needleFraction);
        }
        const float peakInnerRadius =
            radius + static_cast<float>(m_geometry.peakHold.innerRadiusOffsetPixels);
        const float peakOuterRadius =
            radius + static_cast<float>(m_geometry.peakHold.outerRadiusOffsetPixels);
        const std::optional<QPointF> inner =
            m_geometry.movementRayCircleIntersection(QSizeF(w, h), frac, peakInnerRadius);
        const std::optional<QPointF> outer =
            m_geometry.movementRayCircleIntersection(QSizeF(w, h), frac, peakOuterRadius);
        if (inner && outer) {
            QColor peakColor = physicalTheme ? physicalPalette->scaleCalibration
                                             : QColor(0xff, 0x44, 0x44, 0xcc);
            if (physicalTheme) {
                peakColor.setAlpha(0xcc);
            }
            p.setPen(QPen(peakColor,
                          m_geometry.peakHold.lineWidthPixels));
            p.drawLine(*inner, *outer);
        }
    }

    // -- Text readout -- aligned top edges with graph clearance ----------------
    QFont srcFont = font();
    srcFont.setPixelSize(layout.sourceFontPixels);
    const QFontMetrics sfm(srcFont);

    QFont valFont = font();
    valFont.setPixelSize(layout.valueFontPixels);
    valFont.setBold(true);
    const QFontMetrics vfm(valFont);
    // Keep the larger side values clear of the top edge, then align the
    // smaller centered label by its font-box top. Center alignment still left
    // the source label too close to the calibrated arc numbers below it.
    const int valueBaseline = qRound(faceTop) + std::max(sfm.ascent(), vfm.ascent())
        + m_geometry.readout.topExtraPixels;
    const int sourceBaseline =
        valueBaseline - vfm.ascent() + sfm.ascent();
    const QColor sourceColor = physicalTheme ? physicalPalette->secondaryText
                                             : QColor(0x80, 0x90, 0xa0);
    const QColor accentColor = physicalTheme ? physicalPalette->text
                                             : QColor(0x00, 0xb4, 0xd8);
    const QColor valueColor = physicalTheme ? physicalPalette->text
                                            : QColor(0xc8, 0xd8, 0xe8);

    if (m_transmitting) {
        // TX mode: show TX source label (center), mode name (left), value (right)
        static const char* txLabels[] = {"Power", "SWR", "Level", "Compression"};
        const QString srcLabel = txLabels[static_cast<int>(m_txMode)];
        p.setFont(srcFont);
        p.setPen(sourceColor);
        p.drawText(qRound(faceCenterX - sfm.horizontalAdvance(srcLabel) / 2.0),
                   sourceBaseline, srcLabel);

        p.setFont(valFont);
        // Left: mode name in cyan
        p.setPen(accentColor);
        p.drawText(qRound(faceLeft) + m_geometry.readout.sideMarginPixels,
                   valueBaseline, "TX");

        // Right: formatted value
        QString valText;
        switch (m_txMode) {
        case TxMode::Power:       valText = QString("%1 W").arg(m_txPower, 0, 'f', 0); break;
        case TxMode::SWR:         valText = QString("%1").arg(m_txSwr, 0, 'f', 1); break;
        case TxMode::Level:       valText = QString("%1 dB").arg(m_micLevel, 0, 'f', 0); break;
        case TxMode::Compression: valText = QString("%1 dB").arg(-m_compLevel, 0, 'f', 0); break;
        }
        p.setPen(valueColor);
        p.drawText(qRound(faceRight) - vfm.horizontalAdvance(valText)
                       - m_geometry.readout.sideMarginPixels,
                   valueBaseline, valText);

        // ANAN fork build 893 (operator, 29.11): the SWR at the bottom right,
        // coloured by its value.
        if (m_showSwrReadout) {
            QFont swrFont = font();
            swrFont.setPixelSize(std::max(10, qRound(layout.valueFontPixels * 0.8)));
            swrFont.setBold(true);
            const QFontMetrics wfm(swrFont);
            QColor swrColor;
            QString swrText;
            if (m_swrReadoutValid) {
                const float v = std::min(m_swrReadout, 99.99f);
                swrText = QStringLiteral("SWR %1").arg(v, 0, 'f', 2);
                swrColor = v <= 2.0f ? QColor(0x30, 0xd0, 0x50)
                         : v <= 3.0f ? QColor(0xff, 0xd0, 0x20)
                                     : QColor(0xff, 0x44, 0x44);
            } else {
                swrText = QStringLiteral("SWR _.__");
                swrColor = sourceColor;
            }
            p.setFont(swrFont);
            p.setPen(swrColor);
            p.drawText(qRound(faceRight) - wfm.horizontalAdvance(swrText)
                           - m_geometry.readout.sideMarginPixels,
                       qRound(faceBottom) - wfm.descent() - 4, swrText);
        }
    } else {
        // RX mode: show source label (center), S-units (left), dBm (right)
        if (unavailableRxScale) {
            const QString sourceLabel = unavailableRxMeterLabel();
            p.setFont(srcFont);
            p.setPen(sourceColor);
            p.drawText(qRound(faceCenterX - sfm.horizontalAdvance(sourceLabel) / 2.0),
                       sourceBaseline, sourceLabel);

            p.setFont(valFont);
            p.setPen(accentColor);
            p.drawText(qRound(faceLeft) + m_geometry.readout.sideMarginPixels,
                       valueBaseline,
                       QStringLiteral("---"));

            const QString rightText = QStringLiteral("---");
            p.setPen(valueColor);
            p.drawText(qRound(faceRight) - vfm.horizontalAdvance(rightText)
                           - m_geometry.readout.sideMarginPixels,
                       valueBaseline, rightText);
            return;
        }

        p.setFont(srcFont);
        p.setPen(sourceColor);
        const QString source = m_relativeLevel ? tr("RF peak bin") : m_source;
        p.drawText(qRound(faceCenterX - sfm.horizontalAdvance(source) / 2.0),
                   sourceBaseline, source);

        const float displayDbm = (m_rxMode == RxMode::SMeterPeak) ? m_peakDbm : m_levelDbm;

        p.setFont(valFont);
        p.setPen(accentColor);
        // Show S-units based on the displayed value
        const QString sText = sUnitsTextFor(displayDbm);
        p.drawText(qRound(faceLeft) + m_geometry.readout.sideMarginPixels,
                   valueBaseline, sText);

        const QString dbmText = QString(m_relativeLevel ? "%1 dBFS" : "%1 dBm").arg(displayDbm, 0, 'f', 0);
        p.setPen(valueColor);
        p.drawText(qRound(faceRight) - vfm.horizontalAdvance(dbmText)
                       - m_geometry.readout.sideMarginPixels,
                   valueBaseline, dbmText);
    }
}

void SMeterWidget::setPowerScale(int maxWatts, bool hasAmplifier)
{
    if (m_havePowerScale && maxWatts == m_lastMaxWatts && hasAmplifier == m_lastHasAmplifier) {
        return;
    }
    m_havePowerScale = true;
    m_lastMaxWatts = maxWatts;
    m_lastHasAmplifier = hasAmplifier;
    m_powerLabelStepOverride = 0;   // build 578

    if (hasAmplifier) {
        m_powerScaleMax = 2000.0f;
        m_powerRedStart = 1500.0f;
    } else if (maxWatts > 100) {
        m_powerScaleMax = 600.0f;
        m_powerRedStart = 500.0f;
    } else if (maxWatts > 0 && maxWatts <= kQrpMaxWatts) {
        // QRP arc, scaled to the radio's declared limit (QRP spans 1-20 W, so no
        // single constant fits). Same threshold as
        // CrossNeedleMeterGeometry::rangeMultiplierFor so both gauges agree, and the
        // same 1.2x headroom / red-at-rated relationship as the 100 W case.
        m_powerScaleMax = static_cast<float>(maxWatts) * 1.2f;
        m_powerRedStart = static_cast<float>(maxWatts);
    } else {
        m_powerScaleMax = 120.0f;
        m_powerRedStart = 100.0f;
    }
    updateNeedleTarget();
    update();
}

void SMeterWidget::setRatedPowerScale(int ratedWatts)
{
    if (ratedWatts <= 0)
        return;
    const float top = static_cast<float>(ratedWatts) * 1.2f;
    // Whatever setPowerScale() is called with next must apply again.
    m_havePowerScale = false;
    if (m_powerScaleMax == top && m_powerRedStart == static_cast<float>(ratedWatts)
        && m_powerLabelStepOverride == 20)
        return;
    m_powerScaleMax = top;
    m_powerRedStart = static_cast<float>(ratedWatts);
    m_powerLabelStepOverride = 20;
    updateNeedleTarget();
    update();
}

void SMeterWidget::setPowerScaleTop(float topWatts, float redFromWatts)
{
    // ANAN fork build 711: Max Level of Power Meter Calibration.
    if (!(topWatts > 0.0f))
        return;
    m_havePowerScale = false;   // whatever setPowerScale() gets next applies again
    if (m_powerScaleMax == topWatts && m_powerRedStart == redFromWatts
        && m_powerLabelStepOverride == 20)
        return;
    m_powerScaleMax = topWatts;
    m_powerRedStart = redFromWatts;
    m_powerLabelStepOverride = 20;
    updateNeedleTarget();
    update();
}

// --- Peak hold configuration -------------------------------------------------

void SMeterWidget::setPeakHoldEnabled(bool enabled)
{
    m_peakHoldEnabled = enabled;
    m_peakHoldDbm = m_levelDbm;
    m_peakHoldDecayStartDbm = m_levelDbm;
    m_peakHoldTimerRunning = false;
    updateNeedleTarget();
    update();
}

void SMeterWidget::setPeakHoldTimeMs(int ms)
{
    m_peakHoldTimeMs = qBound(100, ms, 2000);
}

void SMeterWidget::setPeakDecayRate(DecayRate rate)
{
    switch (rate) {
    case DecayRate::Fast:   m_peakDecayDbPerSec = 20.0f; break;
    case DecayRate::Medium: m_peakDecayDbPerSec = 10.0f; break;
    case DecayRate::Slow:   m_peakDecayDbPerSec = 5.0f;  break;
    }
}

void SMeterWidget::setPeakDecayRate(const QString& rate)
{
    if (rate == "Fast")        setPeakDecayRate(DecayRate::Fast);
    else if (rate == "Slow")   setPeakDecayRate(DecayRate::Slow);
    else                       setPeakDecayRate(DecayRate::Medium);
}

void SMeterWidget::resetPeak()
{
    m_peakHoldDbm = m_levelDbm;
    m_peakHoldDecayStartDbm = m_levelDbm;
    m_peakHoldTimerRunning = false;
    updateNeedleTarget();
    update();
}

} // namespace AetherSDR
