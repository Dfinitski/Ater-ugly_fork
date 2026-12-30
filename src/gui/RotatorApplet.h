#pragma once

// ANAN fork build 1218: the ROT applet -- an antenna rotator through PSTRotator
// (UDP Control) or Hamlib's rotctld (core/RotatorClient.h). Its bar button is
// there only with View > Appearance > Title Bar > "Rotator Applet" on (build 1219).
//
// The link: PSTRotator / rotctld, host, port, Connect. The heading: the dial
// and the readout -- the REPORTED heading (the white needle), and the one
// asked for (the orange one). Turning: the heading field, then Turn (or
// Enter); or, build 1221 (operator, 30.12), a click on the dial -- the orange
// needle goes there, the field takes the degrees and the turn is sent at
// once, the white needle following it as the antenna turns. Stop and Park.

#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

namespace AetherSDR {

class RotatorClient;
class RotatorDial;   // build 1221 (RotatorApplet.cpp)

class RotatorApplet : public QWidget {
    Q_OBJECT

public:
    explicit RotatorApplet(QWidget* parent = nullptr);

    RotatorClient* client() const { return m_client; }

    // The Appearance check box: off closes the link (and keeps it closed).
    void setFeatureEnabled(bool on);

private:
    void buildUI();
    void toggleConnection();
    void sendTurn();
    void syncState();
    void onLinkChanged(int index);
    void saveSettings();
    void applyHostPort();   // build 1222

    RotatorClient* m_client{nullptr};
    QComboBox*     m_linkCombo{nullptr};
    QLineEdit*     m_hostEdit{nullptr};
    QSpinBox*      m_portSpin{nullptr};
    QPushButton*   m_connectBtn{nullptr};
    QLabel*        m_statusLabel{nullptr};
    RotatorDial*   m_compass{nullptr};
    void turnFromDial(double azimuth);   // build 1221
    QLabel*        m_readout{nullptr};
    QSpinBox*      m_headingSpin{nullptr};
    QPushButton*   m_turnBtn{nullptr};
    QPushButton*   m_stopBtn{nullptr};
    QPushButton*   m_parkBtn{nullptr};
    bool           m_featureOn{false};
    bool           m_hasAsked{false};
    double         m_asked{0.0};
};

} // namespace AetherSDR
