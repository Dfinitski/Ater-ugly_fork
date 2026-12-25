#pragma once

// ANAN fork build 380/381: what the panadapter of a receiver becomes while the
// FTX mode has it (core/ftx/FtxState.h): a thin bar (the mode, the dial, Exit)
// and the waterfall of the mode -- MicronSDR's FtWaterfall, which belongs to
// the FTX window (ftx/FtPanel) and is lent to this view while the mode is on,
// as MicronSDR puts it under its own panorama. Everything else of the mode is
// in that window.

#include <QPointer>
#include <QWidget>

class QFrame;
class QLabel;
class QVBoxLayout;

namespace AetherSDR {

class FtxMapView;

class FtxView : public QWidget {
    Q_OBJECT

public:
    explicit FtxView(QWidget* parent = nullptr);
    ~FtxView() override;

    // The mode's waterfall: shown under the bar at `height` px. The widget
    // stays the caller's: takeWaterfall() hands it back (parentless, hidden)
    // before this view goes.
    void setWaterfall(QWidget* waterfall, int height);
    QWidget* takeWaterfall();
    void setDialText(const QString& text);
    void setAddRxVisible(bool visible);   // build 388: hidden while a second receiver is open
    FtxMapView* map() const { return m_map; }   // build 1131: the map under the waterfall

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

signals:
    void exitRequested();
    void addRxRequested();   // build 385: the "+RX" of the side menu (hidden in FTX)

private:
    QVBoxLayout* m_layout = nullptr;
    QLabel* m_dial = nullptr;
    QWidget* m_addRx = nullptr;
    QPointer<QWidget> m_waterfall;
    // Build 428: the thin frame round the waterfall (shown with it).
    QWidget* m_wfBox = nullptr;
    QFrame* m_wfFrame = nullptr;
    QVBoxLayout* m_wfLayout = nullptr;
    FtxMapView* m_map = nullptr;   // build 1131
};

}  // namespace AetherSDR
