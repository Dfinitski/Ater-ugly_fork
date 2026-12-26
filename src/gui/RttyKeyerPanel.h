#pragma once

// ANAN fork build 1109 (operator, 18.12: "RTTY transmit -- go by MMTTY; the
// macros as the CW ones for now"): the RTTY keyboard, under the received text
// of the RTTY pane (MainWindow moves the one panel to the pane the decoder
// writes to).
//
// As in MMTTY:
//   - what is typed goes into the transmit buffer at once (type-ahead); on
//     receive it waits there and goes out with the next transmission;
//     Backspace takes back a character not yet sent; Enter sends CR LF;
//   - the text already sent is shown in the accent colour;
//   - TX (or Pause) switches transmit on / off at once; RX ends the
//     transmission when the buffer has gone out; Esc: receive now and drop
//     what is not sent; CLR clears the window and the unsent text;
//   - F1..F12 macros (buttons and keys, as the CW keyer's): the macro's text
//     into the buffer, transmit on. In a macro: %c the other station's call
//     (the Call field), %m my call, %r 599, %t UTC hhmm, \ back to receive
//     when everything before it has gone out.

#include <QPointer>
#include <QString>
#include <QVector>
#include <QWidget>
#include <cstdint>

class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QShortcut;
class QTimer;

namespace AetherSDR {

class RttyKeyerPanel : public QWidget {
    Q_OBJECT
public:
    explicit RttyKeyerPanel(QWidget* parent = nullptr);
    ~RttyKeyerPanel() override;

    // The F1..F12 / Pause / Esc shortcuts, on `host` (the main window).
    void attachShortcuts(QWidget* host);

    // The transmitter's state (MainWindow): the TX button follows it.
    void setTransmitting(bool on);
    // F1..F12, Pause and Esc, app-wide while the transmitting receiver is in
    // RTTY (MainWindow::updateKeyerAvailability).
    void setShortcutsEnabled(bool on);
    // Put the other station's call into the Call field (%c).
    void setCall(const QString& call);
    // ANAN fork build 1161: the Call field now, and when it got this call
    // (ms since the epoch, 0: empty) -- the start of the QSO for the log.
    QString call() const;
    qint64 callSetMs() const { return m_callSetMs; }

    static constexpr int kMacroCount = 12;

signals:
    // Transmit on / off asked for (TX, Pause, a macro, RX / \ reached, Esc).
    void txRequested(bool on);
    // ANAN fork build 1141: the Scope button -- the tuning scope window.
    void scopeRequested();
    // ANAN fork build 1161: the Log button -- the QSO into the log.
    void logRequested();

protected:
    bool eventFilter(QObject* obj, QEvent* event) override;

private:
    void sendText(const QString& text);       // into the buffer and the window
    void runMacro(int index);
    QString expandMacro(const QString& text) const;
    void receiveAfterBuffer();                 // RX: after what is queued
    void receiveNow();                         // Esc
    void clearAll();                           // CLR
    void refreshSent();                        // the sent part's colour
    void editMacros();
    void loadMacros();
    void saveMacros();
    void updateMacroButtons();
    QString myCall() const;

    QPlainTextEdit* m_text{nullptr};
    QPushButton* m_txBtn{nullptr};
    QPushButton* m_rxBtn{nullptr};
    QPushButton* m_clrBtn{nullptr};
    QPushButton* m_setupBtn{nullptr};
    QLineEdit* m_callEdit{nullptr};
    QPushButton* m_macroBtns[kMacroCount]{};
    QVector<QPointer<QShortcut>> m_shortcuts;
    QTimer* m_timer{nullptr};

    QString m_macroNames[kMacroCount];
    QString m_macroTexts[kMacroCount];
    QString m_myCall;

    std::uint64_t m_sentBase{0};   // RttyTx::sentCount() at the window's first character
    int m_shownSent{-1};
    bool m_transmitting{false};
    bool m_rxPending{false};       // a back-to-receive mark is in the buffer
    qint64 m_callSetMs{0};         // build 1161: see callSetMs()
};

} // namespace AetherSDR
