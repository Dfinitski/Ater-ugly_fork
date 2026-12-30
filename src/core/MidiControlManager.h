#pragma once

#ifdef HAVE_MIDI

#include <QObject>
#include <QTimer>
#include <QHash>
#include <QVector>
#include <QString>
#include <QStringList>
#include <vector>
#include <functional>
#include <memory>
#include <RtMidi.h>

#include "MidiRelativeCcDecoder.h"
#include "TxCoordinator.h"

namespace AetherSDR {

// ── Data types ──────────────────────────────────────────────────────────────

enum class MidiParamType {
    Slider,    // continuous 0.0–1.0 (CC value / 127, Pitch Bend / 16383)
    Toggle,    // on/off (CC > 63 = on, NoteOn velocity > 0 = toggle)
    Trigger,   // momentary (NoteOn = fire once)
    Gate,      // held on/off (NoteOn vel>0 = 1.0, NoteOff/vel=0 = 0.0) — for CW keying
};

struct MidiParam {
    QString        id;           // e.g., "rx.afGain"
    QString        displayName;  // e.g., "AF Gain"
    QString        category;     // e.g., "RX", "TX", "Phone/CW"
    MidiParamType  type;
    float          rangeMin{0};
    float          rangeMax{100};
    std::function<void(float)>  setter;   // called with scaled value (rangeMin..rangeMax)
    std::function<float()>      getter;   // returns current value (for UI sync)
};

struct MidiBinding {
    enum MsgType { CC = 0, NoteOn = 1, NoteOff = 2, PitchBend = 3 };

    int     channel{-1};     // 0-15, or -1 for "any channel"
    MsgType msgType{CC};
    int     number{0};       // CC# or note# (0-127), ignored for PitchBend
    QString paramId;         // target parameter ID
    bool    inverted{false}; // reverse the value range
    bool    relative{false}; // CC sends relative delta (1-63=CW, 65-127=CCW)
    // ANAN fork build 529: a VFO tune knob only -- progressive tuning, the
    // faster the knob turns the more steps one detent makes.
    bool    progressive{false};
    // Build 530: where it starts, in pulses of the knob per second -- encoders
    // differ (24 detents a turn, 100, 400), so it is set for each knob.
    static constexpr int kProgressiveRateDefault = 30;
    static constexpr int kProgressiveRateMin = 5;
    static constexpr int kProgressiveRateMax = 5000;
    int     progressiveRate{kProgressiveRateDefault};
    // ANAN fork build 1223 (operator, 30.12: two MIDI controllers, each its
    // own bindings): the input port the binding answers -- its name as
    // RtMidi gave it when it was learnt; empty: any port (bindings from
    // before, and the manual form's "Any device"). Last member, so the
    // aggregate initialisations above it keep their meaning.
    QString device;

    // Unique key for hash lookup (the message only; the device is matched
    // separately -- MidiControlManager::findBinding()).
    quint32 key() const {
        int ch = (channel < 0) ? 0xFF : channel;
        int num = (msgType == PitchBend) ? 0xFF : (number & 0x7F);
        return (ch << 16) | (msgType << 8) | num;
    }

    QString sourceDisplayName() const;
};

// ── Manager ─────────────────────────────────────────────────────────────────

class MidiControlManager : public QObject {
    Q_OBJECT

public:
    explicit MidiControlManager(QObject* parent = nullptr);
    ~MidiControlManager() override;
    // Configure once before opening a port. The capture callback reads only
    // immutable/atomic producer state on RtMidi's callback thread.
    void setTxInputCallbacks(std::function<TxCoordinator::Request()> capture,
                             std::function<void()> discard)
    {
        m_captureTxInput = std::move(capture);
        m_discardTxInputs = std::move(discard);
    }

    // Device management
    QStringList availablePorts() const;
    // ANAN fork build 517: the same enumeration, callable from any thread
    // (it touches no member). On Windows it can take seconds -- the MIDI
    // dialog runs it off the interface thread.
    static QStringList enumeratePorts();
    // ANAN fork build 1223: any number of input ports at once. openPort()
    // and openPortByName() open one MORE (a port already open stays as it
    // is); closePort() closes them all, closePortNamed() one.
    bool openPort(int portIndex);
    bool openPortByName(const QString& portName);
    void closePort();
    void closePortNamed(const QString& portName);
    bool isOpen() const;                                  // any port open
    bool isPortOpen(const QString& portName) const;       // that one (exact name)
    QStringList openPortNames() const;
    // The open ports' names, ", " between them (empty: none).
    QString currentPortName() const { return openPortNames().join(QStringLiteral(", ")); }

    // Parameter registry
    void registerParam(const MidiParam& param);
    const QVector<MidiParam>& params() const { return m_params; }
    const MidiParam* findParam(const QString& id) const;

    // The VFO tune knob gets special handling in two places that must agree:
    // Learn forces relative=true on its CC captures here, and the manual
    // entry form mirrors that default (MidiMappingDialog).  One definition
    // so the two can't drift.
    static bool isVfoTuneKnob(const QString& paramId);

    // Binding management
    void addBinding(const MidiBinding& binding);
    void removeBinding(const QString& paramId);
    void clearBindings();
    QVector<MidiBinding>& bindings() { return m_bindings; }
    const QVector<MidiBinding>& bindings() const { return m_bindings; }
    void rebuildIndex();

    // Automation-only injection point used by the agent bridge to exercise the
    // same learned VFO-relative decoder without requiring physical MIDI input.
    Q_INVOKABLE bool injectVfoCcForAutomation(int value);

    // MIDI Learn
    void startLearn(const QString& paramId);
    void cancelLearn();
    bool isLearning() const { return m_learning; }
    QString learningParamId() const { return m_learnParamId; }

signals:
    void portOpened(const QString& name);
    void portClosed();
    void portError(const QString& error);
    void midiActivity(int channel, int msgType, int number, int value);
    void paramValueChanged(const QString& paramId, float normalizedValue);
    // Emitted with the final scaled value plus trace metadata for
    // MainWindow to dispatch the setter on the main thread (#502) and
    // correlate the event for the CW/netCW diagnostic trail (#2336).
    void paramActionTrace(const QString& paramId, float scaledValue,
                          quint64 traceId, quint64 midiCallbackMs,
                          quint64 midiDispatchMs, const TxCoordinator::Request& input);
    // Emitted for relative knobs: accumulated steps with acceleration.
    // Positive = clockwise, negative = counter-clockwise.
    void relativeAction(const QString& paramId, int steps);
    void learnCompleted(const QString& paramId, const MidiBinding& binding);
    void learnCancelled();

private:
    static void rtmidiCallback(double deltatime,
                               std::vector<unsigned char>* message,
                               void* userData);
    void onMidiMessage(int status, int data1, int data2,
                       quint64 traceId, quint64 midiCallbackMs,
                       double rtDeltaSeconds, const TxCoordinator::Request& input,
                       const QString& device);
    std::function<TxCoordinator::Request()> m_captureTxInput;
    std::function<void()> m_discardTxInputs;

    // ANAN fork build 1223: one entry per open input port. The entry is the
    // RtMidi callback's userData, so it stays where it is (unique_ptr) until
    // the port is closed.
    struct Port {
        std::unique_ptr<RtMidiIn> in;
        QString name;                      // as RtMidi named it when opened
        MidiControlManager* self{nullptr};
    };
    std::vector<std::unique_ptr<Port>> m_ports;
    // ANAN fork build 534: the ports to keep trying to open (asked for at
    // start-up, or once open); a port closed on purpose leaves the list. And
    // the last failure logged, so a retry does not fill the log.
    // Build 535: five attempts in all, a second apart (operator).
    // Build 1223: one entry per wanted port.
    static constexpr int kOpenAttempts = 5;
    struct Wanted {
        QString name;
        int     retriesLeft{kOpenAttempts - 1};
        QString lastError;
    };
    QVector<Wanted> m_wanted;
    Wanted* wantedFor(const QString& name);
    void noteOpenFailure(const QString& name, const QString& what);
    // Build 1223: the binding for a message `key` from `device` -- one learnt
    // on that device first, else one for any device; -1: none.
    int findBinding(quint32 key, const QString& device) const;
    bool deviceMatches(const QString& bindingDevice, const QString& device) const;
    static QString encodingKey(const MidiBinding& b);

    QVector<MidiParam>   m_params;
    QHash<QString, int>  m_paramIndex;  // paramId → index into m_params

    QVector<MidiBinding> m_bindings;
    // Build 1223: a message key -> the bindings on it (one per device).
    QHash<quint32, QVector<int>> m_bindingIndex;
    // Keyed by device + message (encodingKey()): two controllers' knobs on
    // the same CC each keep their own encoding.
    QHash<QString, MidiRelativeCcEncoding> m_relativeCcEncodings;
    // Encoding state for the automation-only injectVfoCcForAutomation() path,
    // kept separate from m_relativeCcEncodings so a test injection can never
    // collide with (and mis-lock) a real controller's binding key.
    MidiRelativeCcEncoding m_automationCcEncoding{MidiRelativeCcEncoding::Undetermined};

    bool    m_learning{false};
    QString m_learnParamId;

    QTimer* m_hotplugTimer;

    // Relative knob coalescing: accumulate steps over 20ms, apply acceleration
    struct RelativeAccum {
        int   steps{0};
        int   eventCount{0};     // events in this 20ms window for rate detection
        qint64 lastEventMs{0};   // for inter-event rate measurement
        // Build 529, progressive VFO knobs: when the last steps went out, the
        // smoothed turning rate (detents per second), its direction, and the
        // fraction of a step not sent yet.
        qint64 lastFlushMs{0};
        double rate{0.0};
        int    direction{0};
        double carry{0.0};
    };
    // Build 529: steps to send for `steps` detents of a progressive VFO knob.
    static int progressiveSteps(RelativeAccum& a, int steps, qint64 nowMs, double slowRate);
    [[nodiscard]] bool isProgressiveKnob(const QString& paramId) const;
    // Build 530: the knob's threshold, 0 when it is not progressive.
    [[nodiscard]] int progressiveKnobRate(const QString& paramId) const;
    QHash<QString, RelativeAccum> m_relativeAccum; // paramId → accum
    QTimer* m_relativeTimer{nullptr};
    void accumulateRelativeStep(const QString& paramId, int delta);
    void flushRelativeAccum();
    void dispatchRelativeCc(const MidiBinding& binding, int value);
};

} // namespace AetherSDR

#endif // HAVE_MIDI
