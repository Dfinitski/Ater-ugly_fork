#pragma once

#include <QAudio>
#include <QAudioDevice>
#include <QBuffer>
#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QString>

#include <functional>

class QAudioSink;
class QTimer;

namespace AetherSDR {

// Plays a WAV file on this computer's speakers — the client-side voice keyer's
// PLAY (RFC #4214). Never touches the radio or the transmitter.
//
// Follows QsoRecorder's playback pattern: the output device the operator chose
// (fed through AudioOutputRouter), the shared format ladder, and a request to
// mute live RX for the length of the preview — emitted only once the sink has
// actually started, so a failed open can never strand RX muted (#3230).
class LocalWavPlayer : public QObject {
    Q_OBJECT
public:
    explicit LocalWavPlayer(QObject* parent = nullptr);
    ~LocalWavPlayer() override;

    void setOutputDevice(const QAudioDevice& dev) { m_outputDevice = dev; }

    // ANAN fork build 1243 (operator, 02.01: "Listen goes to every output, the
    // computer and the codec; it must go where the user set it -- into the
    // volume controls, and nowhere the user turned off -- and the receivers
    // must go quiet as on transmit, so only the recording is heard"). Where
    // the radio plays the receive audio itself, the preview goes into that
    // audio path instead of a sound device of its own: hold(true) silences
    // the receivers as an over does, push() hands 24 kHz stereo float blocks
    // to the path (paced here, in real time), hold(false) brings them back.
    // available() is asked at each start; false keeps the sink below.
    struct PcmRoute {
        std::function<bool()> available;
        std::function<void(bool)> hold;
        std::function<void(const QByteArray&)> push;
    };
    void setPcmRoute(PcmRoute route) { m_route = std::move(route); }
    static constexpr int kRouteRate = 24000;

    // Starts playback; false with a reason when the file or device is unusable.
    bool play(const QString& path, QString& error);
    void stop();
    bool isPlaying() const { return m_playing; }

signals:
    void finished();                  // played to the end, or stopped
    void muteRxRequested(bool mute);

private:
    void onSinkState(QAudio::State state);
    void routeTick();   // build 1243

    PcmRoute      m_route;
    bool          m_routed{false};
    QByteArray    m_routePcm;       // mono float at kRouteRate
    qint64        m_routeSent{0};   // frames handed on
    QElapsedTimer m_routeClock;
    QTimer*       m_routeTimer{nullptr};

    QAudioDevice m_outputDevice;
    QAudioSink*  m_sink{nullptr};
    QBuffer      m_buffer;
    QByteArray   m_pcm;
    bool         m_playing{false};
};

} // namespace AetherSDR
