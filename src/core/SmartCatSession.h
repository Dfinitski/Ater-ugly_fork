#pragma once

#include "SmartCatProtocol.h"

#include <QObject>
#include <QIODevice>
#include <QByteArray>
#include <QString>

class QTimer;

namespace AetherSDR {

class RadioModel;
class SliceModel;

// Per-connection session for the SmartSDR CAT protocol.
//
// Wraps SmartCatProtocol (pure request/response) with the byte stream I/O and
// AI mode — the async push of FA/MD updates when slice state changes.
// ANAN port (build 191): the stream is any QIODevice — a TCP client socket
// (owned by the session, ends on disconnect) or the CAT serial port (owned by
// CatPort, a COM port on Windows or a tty device on Linux; no disconnect).
//
// The flexExtensions flag selects whether ZZ-prefixed commands are accepted;
// false = plain Kenwood TS-2000 dialect, true = FlexRadio CAT (default).
class SmartCatSession : public QObject {
    Q_OBJECT

public:
    // ownsDevice: the device is reparented to the session (TCP sockets).
    explicit SmartCatSession(QIODevice* io, RadioModel* model,
                             int vfoA = 0, int vfoB = -1,
                             bool flexExtensions = true,
                             QObject* parent = nullptr,
                             bool ownsDevice = true);
    ~SmartCatSession() override;

    // Thetis ZZ set instead of Flex's (build 192). Call right after construction.
    void setThetisDialect(bool on) { m_protocol.setThetisDialect(on); }

signals:
    void sessionEnded(SmartCatSession* session);

private slots:
    void onReadyRead();
    void onDisconnected();

private:
    // ANAN fork build 895: `level` as in Kenwood AI0..AI3 / ZZAI -- any
    // non-zero turns the push on (Thetis ZZAI / AI: "anything but 0").
    void setAI(int level);
    void send(const QString& data);
    // Build 895: the auto-information push -- every 50 ms the session
    // compares VFO A / VFO B frequency and VFO A mode with what it last sent
    // and sends FA / FB / MD for what changed, so it follows the slices the
    // protocol resolves now (radio connected later, receivers rebuilt).
    void aiTick();

    SmartCatProtocol m_protocol;
    QIODevice*       m_socket;
    RadioModel*      m_model;
    QByteArray       m_buffer;
    bool             m_aiEnabled{false};
    QTimer*          m_aiTimer{nullptr};
    QString          m_aiLastA;     // last FA / FB / MD sent
    QString          m_aiLastB;
    QString          m_aiLastMode;
};

} // namespace AetherSDR
