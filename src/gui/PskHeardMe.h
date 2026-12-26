#pragma once

// ANAN fork build 1164 (operator, 26.12: "can we put on the map who receives
// me in FT8?"): who hears my signal -- the reception reports of my call that
// the receiving stations send to PSK Reporter, live from its MQTT feed
// (mqtt.pskreporter.info, MQTT 3.1.1 over TLS, port 1884, no account): one
// subscription pskr/filter/v2/+/+/<my call>/# (a '/' of the call written '.'),
// every band and mode -- the map takes the band and mode it shows. Only live
// spots (the feed has no history); the receivers send them in batches, often
// every 5 minutes, so a report comes some minutes after the transmission.
// The spots of the last 3 hours are kept while the program runs.
//
// Only the part of MQTT a subscriber needs, by hand on a QSslSocket (Qt has
// no MQTT in this build): CONNECT, SUBSCRIBE, PINGREQ; CONNACK, SUBACK,
// PUBLISH (QoS 0), PINGRESP. One connection, reconnected after 5 s .. 2 min.

#include <QByteArray>
#include <QDateTime>
#include <QObject>
#include <QString>
#include <QVector>

class QSslSocket;
class QTimer;

namespace AetherSDR {

class PskHeardMe : public QObject {
    Q_OBJECT

public:
    struct Report {
        QString rxCall, rxGrid, band, mode;
        int snr = 0;
        qint64 freqHz = 0;
        QDateTime time;          // when the receiver reported it (UTC)
    };

    explicit PskHeardMe(QObject* parent = nullptr);
    ~PskHeardMe() override;

    // My call ("" or off: no connection). Changing it starts again.
    void setCall(const QString& call);
    void setEnabled(bool on);
    bool enabled() const { return m_enabled; }

    // The reports of the last maxAgeSec on this band and mode ("" = any),
    // the newest of each receiver.
    QVector<Report> reports(int maxAgeSec, const QString& band, const QString& mode) const;
    QString stateText() const { return m_state; }

signals:
    void reportsChanged();
    void stateChanged(const QString& text);

private:
    void apply();
    void openConnection();
    void closeConnection();
    void scheduleReconnect();
    void onReadyRead();
    void handlePacket(quint8 type, const QByteArray& body);
    void sendPacket(quint8 header, const QByteArray& body);
    void setState(const QString& s);
    static QByteArray mqttString(const QByteArray& s);

    QSslSocket* m_sock = nullptr;
    QTimer* m_ping = nullptr;
    QTimer* m_retry = nullptr;
    QByteArray m_in;
    QString m_call;
    QString m_subscribedCall;
    QString m_state;
    bool m_enabled = false;
    bool m_connected = false;   // CONNACK accepted
    int m_retryMs = 5000;
    QVector<Report> m_reports;
};

} // namespace AetherSDR
