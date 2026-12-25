// AetherSDR, build 1135: the UDP protocol of WSJT-X (Network/NetworkMessage.hpp,
// Network/MessageClient.cpp of WSJT-X 3.0), the client side -- what WSJT-X, JTDX and MSHV
// talk to the loggers and their companions with (JTAlert, Log4OM, GridTracker, DXKeeper,
// N1MM+'s WSJT-X interface, ...).
//
// Datagrams to one server (host: port, unicast or a multicast group), each one
//   quint32 magic 0xadbccbda, quint32 schema, quint32 type, utf8 id, then the fields,
// written by QDataStream (big endian; schema 2 = Qt_5_2, 3 = Qt_5_4; float as double; utf8 = a
// QByteArray: quint32 size + the bytes, 0xffffffff for a null one). The client starts with
// schema 2 and takes the server's schema (never above 3) from the first datagram it gets.
//   Out: Heartbeat (0, every 15 s and at the start), Status (1, when it changes), Decode (2),
//        Clear (3), QSO Logged (5), Close (6, at the end), WSPR Decode (10), Logged ADIF (12).
//   In (with "accept requests" on, as WSJT-X): Clear (3), Reply (4), Close (6), Replay (7),
//        Halt Tx (8), Free Text (9), Location (11), Highlight Callsign (13),
//        Switch Configuration (14), Configure (15), Annotation Info (16): signals here, the
//        window (FtPanel) does what WSJT-X's main window does with them.
// Unknown types and fields after the known ones are ignored (the rules of the protocol).
#ifndef FTUDP_H
#define FTUDP_H

#include <QObject>
#include <QByteArray>
#include <QColor>
#include <QDateTime>
#include <QHostAddress>
#include <QString>
#include <QTime>

class QUdpSocket;
class QTimer;

class FtUdp : public QObject
{
    Q_OBJECT
public:
    static const quint32 kNone = 0xffffffffu;   // "not applicable" / "no change" of a quint32

    explicit FtUdp(const QString &id, const QString &version, const QString &revision, QObject *parent = nullptr);
    ~FtUdp() override;

    // host empty or port 0: nothing sent (off); a multicast group: TTL for it
    void setServer(const QString &host, quint16 port, int ttl = 1);
    void setAcceptRequests(bool on) { accept = on; }
    bool isOn() const { return port != 0 && !server.isNull(); }
    QString serverText() const;

    struct Status
    {
        quint64 dialHz = 0;
        QString mode, dxCall, report, txMode;
        bool txEnabled = false, transmitting = false, decoding = false;
        quint32 rxDf = 0, txDf = 0;
        QString deCall, deGrid, dxGrid;
        bool txWatchdog = false;
        QString subMode;
        bool fastMode = false;
        quint8 specialOp = 0;
        quint32 freqTolerance = kNone, trPeriod = kNone;
        QString configName, txMessage;
    };
    // sent when it differs from the last one sent (force: always)
    void status(const Status &s, bool force = false);
    void decode(bool isNew, const QTime &time, qint32 snr, double dt, quint32 df, const QString &mode,
                const QString &message, bool lowConfidence, bool offAir);
    void wsprDecode(bool isNew, const QTime &time, qint32 snr, double dt, quint64 freqHz, qint32 drift,
                    const QString &call, const QString &grid, qint32 dbm, bool offAir);
    void clear();
    void qsoLogged(const QDateTime &off, const QString &dxCall, const QString &dxGrid, quint64 txFreqHz,
                   const QString &mode, const QString &rptSent, const QString &rptRcvd, const QString &txPower,
                   const QString &comments, const QString &name, const QDateTime &on, const QString &opCall,
                   const QString &myCall, const QString &myGrid, const QString &exchSent, const QString &exchRcvd,
                   const QString &propMode);
    void loggedAdif(const QByteArray &adifRecord);   // one record, with its <eor>
    void heartbeat();
    void closeDown();                                // Close (6): the client goes away

signals:
    void replyRequested(QTime time, int snr, double dt, quint32 df, QString mode, QString message,
                        bool lowConfidence, quint8 modifiers);
    void clearRequested(int window);                 // 0 Band activity, 1 Rx frequency, 2 both
    void closeRequested();
    void replayRequested();
    void haltTxRequested(bool autoOnly);
    void freeTextRequested(QString text, bool send);
    void locationRequested(QString location);
    void highlightRequested(QString call, QColor bg, QColor fg, bool lastOnly);
    void switchConfigurationRequested(QString name);
    void configureRequested(QString mode, quint32 freqTolerance, QString subMode, bool fast, quint32 trPeriod,
                            quint32 rxDf, QString dxCall, QString dxGrid, bool generate);
    void annotationRequested(QString dxCall, bool sortOrderProvided, quint32 sortOrder);
    void error(QString text);

private:
    QUdpSocket *sock;
    QTimer *hbTimer;
    QString id, version, revision;
    QHostAddress server;
    quint16 port = 0;
    int ttl = 1;
    bool accept = false;
    quint32 schema = 2;                 // 2 until the server says (as MessageClient)
    QByteArray lastSent, lastStatus;
    void send(const QByteArray &m, bool allowDuplicate = false);
    void onReadyRead();
    void parse(const QByteArray &d);
};

#endif
