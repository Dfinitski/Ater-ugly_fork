#pragma once

// ANAN-100D port: Wideband Monitor -- the raw ADC spectrum, DC .. 61.44 MHz,
// from Protocol 2 wideband data (port 1027 = ADC1, 1028 = ADC2; General
// packet bytes 23..28). Each frame is 16384 contiguous 16-bit samples at
// 122.88 Msps (32 packets x 512); one Blackman-Harris FFT per frame, 7.5 kHz
// bins, averaged in power, shown as a trace and a waterfall. Unlike Thetis,
// which pushes every 512-sample packet into a streaming analyzer as if the
// frames were continuous, a frame here is transformed only when all of its
// packets arrived in order.

#include "gui/PersistentDialog.h"

#include <QImage>
#include <QPointer>
#include <QVector>
#include <QWidget>

#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QSpinBox;

namespace AetherSDR {

class RadioModel;

class WidebandView : public QWidget {
    Q_OBJECT
public:
    explicit WidebandView(QWidget* parent = nullptr);
    // dB per bin, DC .. Nyquist; binHz = Nyquist / (bins - 1).
    void setFrame(const std::vector<float>& db, double binHz);
    // MicronSDR branch, build 934: the trace without (addRow false) or with a
    // waterfall row; the range DC .. nyquistHz (the view back to all of it).
    void setTrace(const std::vector<float>& db, double binHz, bool addRow);
    void setNyquistHz(double hz);
    double viewLoHz() const { return m_viewLo; }
    double viewHiHz() const { return m_viewHi; }
    void setLevels(float topDb, float bottomDb);
    void setMarkerHz(double hz);
    void clearWaterfall();

signals:
    void hoverInfo(const QString& text);
    void tuneRequested(double hz);
    void viewChanged();   // build 934: a zoom step, the end of a drag

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    QRect plotRect() const;
    QRect waterfallRect() const;
    double xToHz(int x) const;
    int hzToX(double hz) const;
    void addWaterfallRow();
    void clampView();
    float levelAt(double hz) const;

    std::vector<float> m_db;
    double m_binHz = 0.0;
    double m_viewLo = 0.0;
    double m_viewHi = 61.44e6;
    double m_nyq = 61.44e6;   // build 934: 38.4 MHz on the Micron
    float m_top = -20.0f;
    float m_bottom = -130.0f;
    double m_markerHz = 0.0;
    QImage m_wf;
    bool m_dragging = false;
    Qt::MouseButton m_dragButton = Qt::NoButton;   // build 684: left or right
    int m_dragX = 0;
    double m_dragLo = 0.0;
};

class WidebandMonitorDialog : public PersistentDialog {
    Q_OBJECT
public:
    explicit WidebandMonitorDialog(RadioModel* model, QWidget* parent = nullptr);
    ~WidebandMonitorDialog() override;

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void attachTransport();
    void pushEnable(bool on);
    void pushBypass();   // build 683
    void onFrame(int adc, const QVector<float>& samples);
    // MicronSDR branch, build 934 (operator, 30.11): on the Micron the window
    // is put together from band scope parts (MicronTransport::setMicronSweep).
    void applyMicronUi(bool micron);
    void applySourceUi();   // build 938
    void onMicronSegment(const QList<float>& dbfs, double firstBinHz, double binHz, bool sweepEnd);
    void saveSettings();

    RadioModel* m_model = nullptr;
    QPointer<QObject> m_transport;
    QMetaObject::Connection m_frameConn;
    QMetaObject::Connection m_segConn;   // build 934
    bool m_micron = false;
    QLabel* m_adcLabel = nullptr;
    QLabel* m_rateLabel = nullptr;
    QWidget* m_micronBox = nullptr;       // the sweep's timing fields
    QComboBox* m_periodCombo = nullptr;
    QSpinBox* m_skipSpin = nullptr;
    QSpinBox* m_settleSpin = nullptr;
    QSpinBox* m_framesSpin = nullptr;
    QSpinBox* m_cutSpin = nullptr;
    QCheckBox* m_panFeedBox = nullptr;   // build 936
    QMetaObject::Connection m_statsConn;
    // Build 938: the source (RX1 / BS0) and RX1's fields.
    QComboBox* m_sourceCombo = nullptr;
    QWidget* m_bs0Box = nullptr;
    QWidget* m_rx1Box = nullptr;
    QComboBox* m_rx1RateCombo = nullptr;
    QComboBox* m_rx1FftCombo = nullptr;
    QSpinBox* m_rx1SettleSpin = nullptr;
    QSpinBox* m_rx1AvgSpin = nullptr;
    QSpinBox* m_rx1CutSpin = nullptr;
    QComboBox* m_rx1UsbCombo = nullptr;
    QCheckBox* m_rx1EchoBox = nullptr;
    QCheckBox* m_rx1InvertBox = nullptr;
    QMetaObject::Connection m_rx1StatsConn;
    std::vector<float> m_mPow;            // the range, power per 375 Hz bin (-1: none yet)
    std::vector<float> m_mDb;
    int m_mSegments = 0;
    WidebandView* m_view = nullptr;
    QComboBox* m_adcCombo = nullptr;
    QComboBox* m_rateCombo = nullptr;
    QCheckBox* m_bypassBtn = nullptr;   // build 683: BPF Bypass (689: a check box)
    QSpinBox* m_avgSpin = nullptr;
    QSpinBox* m_topSpin = nullptr;
    QSpinBox* m_bottomSpin = nullptr;
    QLabel* m_info = nullptr;
    QLabel* m_status = nullptr;

    std::vector<float> m_window;
    float m_windowSum = 1.0f;
    std::vector<float> m_re, m_im;
    std::vector<int> m_bitrev;
    std::vector<float> m_avgPower;
    std::vector<float> m_db;
    int m_frames = 0;
    bool m_enabled = false;
    int m_framesLogged = 0;
};

} // namespace AetherSDR
