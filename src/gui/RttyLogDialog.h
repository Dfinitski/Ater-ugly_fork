#pragma once

// ANAN fork build 1161 (a user: "RTTY works properly, but you have to enter
// the entries into the log manually"): the QSO of the RTTY keyboard for the
// log -- the Call, the reports (599 / 599), name, QTH, locator, comment, the
// times (UTC), the frequency and the power, filled in and editable. What is
// done with it (the FTX window's ADIF log, the logger by WSJT-X UDP, QRZ.com):
// MainWindow::rttyLogQso.

#include "ftx/FtNet.h"

#include <QDialog>

class QDateTimeEdit;
class QDoubleSpinBox;
class QLineEdit;

namespace AetherSDR {

class RttyLogDialog : public QDialog {
public:
    RttyLogDialog(const FtLog::Qso& q, QWidget* parent = nullptr);
    FtLog::Qso qso() const;     // the fields as edited

private:
    FtLog::Qso m_q;
    QLineEdit* m_call{nullptr};
    QLineEdit* m_sent{nullptr};
    QLineEdit* m_rcvd{nullptr};
    QLineEdit* m_name{nullptr};
    QLineEdit* m_qth{nullptr};
    QLineEdit* m_grid{nullptr};
    QLineEdit* m_comment{nullptr};
    QDateTimeEdit* m_on{nullptr};
    QDateTimeEdit* m_off{nullptr};
    QDoubleSpinBox* m_freq{nullptr};
    QDoubleSpinBox* m_power{nullptr};
};

} // namespace AetherSDR
