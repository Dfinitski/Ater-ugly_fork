#pragma once

// ANAN fork build 1141 (a user, 25.12: "an additional window with an FFT
// display / XY scope would be very useful, to watch the frequency markers"):
// the RTTY tuning scope, as MMTTY's -- a window of its own with
//   - the spectrum of the audio the RTTY decoder takes (4096-point FFT at
//     24 kHz, 5.9 Hz a bin), around the mark and space, with their markers;
//   - the XY scope: the mark filter's output across, the space filter's
//     up: a tuned signal draws a flat ellipse on mark and a tall one on
//     space (a cross), a mistuned one tilted ovals.
// The data: RttyDecoder::scopeSnapshot(), wanted only while the window shows.

#include <QPointer>
#include <QWidget>

#include <complex>
#include <vector>

class QLabel;
class QTimer;

namespace AetherSDR {

class RttyDecoder;

class RttyScopeWindow : public QWidget {
    Q_OBJECT

public:
    explicit RttyScopeWindow(RttyDecoder* decoder, QWidget* parent = nullptr);
    ~RttyScopeWindow() override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    void tick();
    void saveGeometryNow();

    RttyDecoder* m_decoder = nullptr;
    QTimer* m_timer = nullptr;
    std::vector<float> m_audio, m_mark, m_space;
    std::vector<std::complex<float>> m_fft;
    std::vector<float> m_window;     // Hann
    std::vector<float> m_db;         // the spectrum, averaged (dB)
    bool m_haveData = false;
};

}  // namespace AetherSDR
