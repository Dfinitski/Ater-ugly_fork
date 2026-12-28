#pragma once

// ANAN fork build 1184 (operator, 28.12: "diversity as an applet with a new
// Div button: docked, only the most important buttons and controls; expanded,
// the full settings, controls, graphs, information. Ideally the automatic one
// works with the applet folded, the expanded one is for the experimenters").
//
// The controls of AnanDiversity (core/backends/anan/AnanDiversity.h): the
// receiver A (RX1) from the mix of the radio's two ADCs, the auxiliary stream's
// gain and phase set by hand or by WDSP 2.2.0's Adaptive Null Estimator.
//
// Docked: DIV / AUTO, the estimator's mode and Acquire, its state in a word or
// two with the change of the passband's power, the gain and phase, and which
// stream is heard. Build 1195 (operator, 28.12: "as the PS applet -- the
// applet as it is, a button opening a Diversity window, as Amp View"): the
// button "Div View..." opens the window with Hold,
// Combine, Copy to Manual, Restart, the estimator's settings, the multiplier
// on a polar plot, the history of the null, and every reading (until 1194
// shown in the popped-out applet). Popped out, the applet is as docked.
// Build 1197: the reference ADC in the applet (ADC1 / ADC2, beside Div View);
// the polar plot twice as large, and with AUTO off a point put on it sets the
// manual gain and phase.

#include <QWidget>

#include <deque>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGridLayout;
class QLabel;
class QPushButton;
class QSlider;
class QTimer;

namespace AetherSDR {

class DivPolarPlot;
class DivHistoryPlot;
class PersistentDialog;

class DivApplet : public QWidget {
    Q_OBJECT

public:
    explicit DivApplet(QWidget* parent = nullptr);

    // Build 1195: popped out or docked, the same compact page (the rest is in
    // the Div View window); kept for AppletPanel's dock-mode signal.
    void setFloating(bool on);

private:
    void loadControls();
    void pushSettings();          // the controls to AnanDiversity
    void refresh();               // the engine's status to the readings
    void updateEnables();

    bool m_loading = false;
    bool m_floating = false;
    QTimer* m_timer = nullptr;
    QTimer* m_saveTimer = nullptr;

    // Docked page
    QPushButton* m_divBtn = nullptr;
    QPushButton* m_autoBtn = nullptr;
    QComboBox* m_mode = nullptr;
    QPushButton* m_acquireBtn = nullptr;
    QLabel* m_stateLamp = nullptr;
    QLabel* m_stateText = nullptr;
    QSlider* m_gain = nullptr;
    QLabel* m_gainValue = nullptr;
    QSlider* m_phase = nullptr;
    QLabel* m_phaseValue = nullptr;
    QPushButton* m_outRef = nullptr;
    QPushButton* m_outAux = nullptr;
    QPushButton* m_outMix = nullptr;
    QLabel* m_reason = nullptr;
    QPushButton* m_viewBtn = nullptr;      // build 1195: "Div View..."
    PersistentDialog* m_view = nullptr;    // build 1195: the window (kept, hidden on close)

    // The Div View window's page (build 1195; until 1194 the popped-out page)
    QWidget* m_large = nullptr;
    QComboBox* m_refAdc = nullptr;
    QPushButton* m_holdBtn = nullptr;
    QPushButton* m_combineBtn = nullptr;
    QPushButton* m_copyBtn = nullptr;
    QPushButton* m_restartBtn = nullptr;
    QDoubleSpinBox* m_tau = nullptr;
    QDoubleSpinBox* m_threshold = nullptr;
    QDoubleSpinBox* m_guard = nullptr;
    QDoubleSpinBox* m_halfWidth = nullptr;
    DivPolarPlot* m_polar = nullptr;
    DivHistoryPlot* m_history = nullptr;
    QGridLayout* m_infoGrid = nullptr;
    QLabel* m_info[24] = {};

    // The estimator's multiplier in force (from the status), for Copy to Manual.
    double m_lastMag = 1.0;
    double m_lastPhaseDeg = 180.0;
    bool m_lastNulling = false;
    unsigned m_lastSeq = 0;
};

} // namespace AetherSDR
