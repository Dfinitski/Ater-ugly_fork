#pragma once

// ANAN fork build 1218 (operator, 30.12: a user asks for PSTRotator; "we make
// the applet, its button switched on by a check box in Appearance; Hamlib as a
// connection too").
//
// One antenna rotator, reached through either:
//   - PSTRotator's UDP Control (Setup > UDP Control on its side): commands to
//     host:port (12000 by default), each in <PST>...</PST>:
//       <PST><AZIMUTH>85.0</AZIMUTH></PST>   turn to 85 degrees
//       <PST><STOP>1</STOP></PST>            stop
//       <PST><PARK>1</PARK></PST>            park
//       <PST>AZ?</PST>                       ask the heading
//     the answer, "AZ:123.4" (CR), comes back to port + 1 -- this side listens
//     there;
//   - Hamlib's rotctld (TCP, 4533 by default), one command a line:
//       p              -> "<az>\n<el>\n"
//       P <az> <el>    -> "RPRT 0"
//       S / K          -> "RPRT 0" (stop / park)
//     a negative RPRT is the rotator's error.
// The heading is asked once a second. Main-thread only. Numbers on the wire
// are always written with a point, whatever the locale.

#include <QHostAddress>
#include <QObject>
#include <QString>

class QTcpSocket;
class QTimer;
class QUdpSocket;

namespace AetherSDR {

class RotatorClient : public QObject {
    Q_OBJECT

public:
    enum class Link { PstRotator = 0, Rotctld = 1 };

    static constexpr quint16 kPstDefaultPort = 12000;
    static constexpr quint16 kRotctldDefaultPort = 4533;

    explicit RotatorClient(QObject* parent = nullptr);
    ~RotatorClient() override;

    // Start talking (and keep trying) until stop().
    void start(Link link, const QString& host, quint16 port);
    void stopLink();

    bool    running() const { return m_running; }
    // A heading has come in within the last few seconds.
    bool    online() const { return m_online; }
    bool    hasHeading() const { return m_hasHeading; }
    double  heading() const { return m_heading; }
    Link    link() const { return m_link; }
    QString lastError() const { return m_lastError; }

    // Commands. False when not running (nothing sent).
    bool turnTo(double azimuth);
    bool stopRotator();
    bool park();

signals:
    void headingChanged(double azimuth);
    void stateChanged();

private:
    void poll();
    void sendPst(const QByteArray& body);
    void sendRotctld(const QByteArray& line);
    void onUdpReady();
    void onTcpReady();
    void onTcpConnected();
    void onTcpDisconnected();
    void connectTcp();
    void setOnline(bool online);
    void setError(const QString& text);
    void gotHeading(double az);

    Link        m_link{Link::PstRotator};
    QString     m_host;
    QHostAddress m_addr;
    quint16     m_port{kPstDefaultPort};
    bool        m_running{false};
    bool        m_online{false};
    bool        m_hasHeading{false};
    double      m_heading{0.0};
    double      m_elevation{0.0};
    qint64      m_lastHeardMs{0};
    QString     m_lastError;

    QUdpSocket* m_udp{nullptr};
    QTcpSocket* m_tcp{nullptr};
    QByteArray  m_tcpBuf;
    int         m_awaitPos{0};         // rotctld: lines of a 'p' answer still to come
    qint64      m_pSentMs{0};
    QTimer*     m_pollTimer{nullptr};
    QTimer*     m_retryTimer{nullptr};
};

} // namespace AetherSDR
