#ifdef HAVE_MIDI

#include "MidiControlManager.h"
#include "CwTrace.h"
#include "LogManager.h"
#include "ThreadName.h"

#include <algorithm>
#include <RtMidi.h>
#include <QDateTime>
#include <QDebug>
#include <QSet>
#include <cmath>

namespace AetherSDR {

namespace {

QString midiMsgTypeName(MidiBinding::MsgType type)
{
    switch (type) {
    case MidiBinding::CC:        return QStringLiteral("CC");
    case MidiBinding::NoteOn:    return QStringLiteral("NoteOn");
    case MidiBinding::NoteOff:   return QStringLiteral("NoteOff");
    case MidiBinding::PitchBend: return QStringLiteral("PitchBend");
    }
    return QStringLiteral("Unknown");
}

bool isCwMomentaryParamId(const QString& paramId)
{
    return paramId == QLatin1String("cwkey")
        || paramId == QLatin1String("cwdit")
        || paramId == QLatin1String("cwdah")
        || paramId == QLatin1String("cw.key")
        || paramId == QLatin1String("cw.dit")
        || paramId == QLatin1String("cw.dah");
}

bool isVfoTuneKnobParamId(const QString& paramId)
{
    return AetherSDR::MidiControlManager::isVfoTuneKnob(paramId);
}

int relativeCcDelta(int value)
{
    return (value < 64) ? value : (value - 128);
}

} // namespace

bool MidiControlManager::isVfoTuneKnob(const QString& paramId)
{
    // ANAN fork build 316: rx.tuneKnob is VFO A's knob, rx.tuneKnobB VFO B's;
    // both are endless tuning dials.
    // Build 476: and the knobs of VFO A', B', C, D.
    return paramId == QLatin1String("rx.tuneKnob") || paramId == QLatin1String("rx.tuneKnobB")
        || paramId == QLatin1String("rx.tuneKnobA2") || paramId == QLatin1String("rx.tuneKnobB2")
        || paramId == QLatin1String("rx.tuneKnobC") || paramId == QLatin1String("rx.tuneKnobD")
        // ANAN fork build 786 (operator, 26.11): the RIT knob is an endless
        // knob too -- learned relative, decoded and coalesced as these are.
        || paramId == QLatin1String("rx.ritKnob")
        || paramId == QLatin1String("rx.xitKnob")    // build 807
        // Build 839 (operator, 27.11: "the MIDI panadapter zoom knob only
        // goes to the maximum"): an endless zoom knob, decoded the same way.
        || paramId == QLatin1String("global.panZoomKnob");
}

// ── MidiBinding helpers ─────────────────────────────────────────────────────

QString MidiBinding::sourceDisplayName() const
{
    // ANAN fork build 1223: the device, when the binding is for one.
    const QString dev = device.isEmpty() ? QString() : QStringLiteral("[%1] ").arg(device);
    QString typeName;
    switch (msgType) {
    case CC:       typeName = QString("CC #%1").arg(number); break;
    case NoteOn:   typeName = QString("Note %1").arg(number); break;
    case NoteOff:  typeName = QString("NoteOff %1").arg(number); break;
    case PitchBend: typeName = "Pitch Bend"; break;
    }
    if (channel >= 0)
        return dev + QString("Ch %1 %2").arg(channel + 1).arg(typeName);
    return dev + typeName;
}

// ── MidiControlManager ──────────────────────────────────────────────────────

MidiControlManager::MidiControlManager(QObject* parent)
    : QObject(parent)
    , m_hotplugTimer(new QTimer(this))
    , m_relativeTimer(new QTimer(this))
{
    // ANAN fork build 535 (operator, 20.11: "5 s is too long -- five attempts
    // in all, one second apart"). One tick a second: with the port open it
    // only refills the attempts; with it closed it spends one and tries.
    // Build 1223: the same for every wanted port.
    m_hotplugTimer->setInterval(1000);
    connect(m_hotplugTimer, &QTimer::timeout, this, [this] {
        bool pending = false;
        QStringList toTry;
        for (Wanted& w : m_wanted) {
            bool open = false;
            for (const auto& port : m_ports) {
                if (port->in && port->in->isPortOpen()
                    && port->name.contains(w.name, Qt::CaseInsensitive)) {
                    open = true;
                    break;
                }
            }
            if (open) {
                w.retriesLeft = kOpenAttempts - 1;
                pending = true;   // keep watching it
                continue;
            }
            if (w.retriesLeft <= 0)
                continue;
            --w.retriesLeft;
            pending = true;
            toTry << w.name;
        }
        for (const QString& name : toTry)
            openPortByName(name);
        if (!pending)
            m_hotplugTimer->stop();
    });

    // Coalesce relative knob events every 20ms. Some generic relative controls
    // use density-based acceleration below, but VFO tune pulses are passed
    // through exactly so controller detents map to radio step increments.
    m_relativeTimer->setInterval(20);
    connect(m_relativeTimer, &QTimer::timeout, this, &MidiControlManager::flushRelativeAccum);
}

MidiControlManager::~MidiControlManager()
{
    closePort();
}

// ── Device management ───────────────────────────────────────────────────────

QStringList MidiControlManager::availablePorts() const
{
    return enumeratePorts();
}

QStringList MidiControlManager::enumeratePorts()
{
    QStringList result;
    try {
        RtMidiIn probe;
        unsigned int n = probe.getPortCount();
        for (unsigned int i = 0; i < n; ++i)
            result.append(QString::fromStdString(probe.getPortName(i)));
    } catch (const RtMidiError& e) {
        qCWarning(lcDevices) << "MidiControlManager: error enumerating ports:" << e.what();
    }
    return result;
}

// ANAN fork build 534 (operator, 20.11, a user's log: at start-up
// "MidiControlManager: open failed: MidiInWinMM::openPort: error creating
// Windows MM MIDI input port", and the controller stayed dead). The port was
// busy at that moment (the same Arduino's serial port answered "access
// denied" in the same millisecond) -- and OUR ERROR made that final: the
// reconnect timer was started only by a successful open, and every attempt
// began with closePort(), which stops it. So a port that could not be opened
// at start-up was never tried again, and a controller unplugged later was
// tried once. Now the port asked for is remembered (m_retryName) and tried
// again -- build 535: five attempts in all, a second apart -- until it opens
// or closePort() is called (Disconnect, shutdown).
MidiControlManager::Wanted* MidiControlManager::wantedFor(const QString& name)
{
    for (Wanted& w : m_wanted) {
        if (w.name == name)
            return &w;
    }
    return nullptr;
}

void MidiControlManager::noteOpenFailure(const QString& name, const QString& what)
{
    Wanted* w = wantedFor(name);
    const bool more = w && w->retriesLeft > 0;
    if (more)
        m_hotplugTimer->start();
    if (w && what == w->lastError && more)
        return;   // the same failure as a second ago: said once, and at the end
    if (w)
        w->lastError = what;
    qCWarning(lcDevices).noquote()
        << "MidiControlManager: open failed:" << name << "--" << what
        << (more ? QStringLiteral("-- %1 more attempt(s), 1 s apart").arg(w->retriesLeft)
                 : QStringLiteral("-- no more attempts"));
    emit portError(what);
}

bool MidiControlManager::openPort(int portIndex)
{
    QString name;
    try {
        auto port = std::make_unique<Port>();
        port->self = this;
        port->in = std::make_unique<RtMidiIn>();
        if (static_cast<unsigned>(portIndex) >= port->in->getPortCount()) {
            qCWarning(lcDevices) << "MidiControlManager: port index" << portIndex << "out of range";
            return false;
        }
        name = QString::fromStdString(port->in->getPortName(portIndex));
        // Build 1223: a port already open stays as it is.
        if (isPortOpen(name))
            return true;
        port->name = name;
        port->in->openPort(portIndex);
        port->in->setCallback(&rtmidiCallback, port.get());
        port->in->ignoreTypes(true, true, true); // ignore sysex, timing, active sensing
        m_ports.push_back(std::move(port));
        qCInfo(lcDevices) << "MidiControlManager: opened port" << name
                          << "--" << m_ports.size() << "open";
        Wanted* w = wantedFor(name);
        if (!w) {
            m_wanted.append(Wanted{name});
            w = &m_wanted.last();
        }
        w->retriesLeft = kOpenAttempts - 1;
        w->lastError.clear();
        m_hotplugTimer->start();
        emit portOpened(name);
        return true;
    } catch (const RtMidiError& e) {
        noteOpenFailure(name.isEmpty() ? QStringLiteral("port %1").arg(portIndex) : name,
                        QString::fromStdString(e.getMessage()));
        return false;
    }
}

bool MidiControlManager::openPortByName(const QString& portName)
{
    if (portName.isEmpty())
        return false;
    if (!wantedFor(portName))
        m_wanted.append(Wanted{portName});   // build 534: wanted until closed
    try {
        RtMidiIn probe;
        unsigned int n = probe.getPortCount();
        // An exact name first (two of the same controller differ only by
        // the number RtMidi adds), else the first that contains it.
        int found = -1;
        for (unsigned int i = 0; i < n; ++i) {
            const QString pn = QString::fromStdString(probe.getPortName(i));
            if (pn == portName) { found = static_cast<int>(i); break; }
            if (found < 0 && pn.contains(portName, Qt::CaseInsensitive)) found = static_cast<int>(i);
        }
        if (found >= 0)
            return openPort(found);
    } catch (const RtMidiError& e) {
        noteOpenFailure(portName, QString::fromStdString(e.getMessage()));
        return false;
    }
    // Not in the list (not plugged in, or not enumerated yet): look again.
    Wanted* w = wantedFor(portName);
    if (w && w->retriesLeft > 0)
        m_hotplugTimer->start();
    return false;
}

void MidiControlManager::closePort()
{
    if (m_discardTxInputs) { m_discardTxInputs(); }
    m_hotplugTimer->stop();
    m_wanted.clear();   // build 534: closed on purpose -- no more attempts
    for (auto& port : m_ports) {
        try {
            if (port->in && port->in->isPortOpen())
                port->in->closePort();
        } catch (...) {}
        port->in.reset();
    }
    m_ports.clear();
    emit portClosed();
}

// Build 1223: one port, the others stay open.
void MidiControlManager::closePortNamed(const QString& portName)
{
    for (int i = m_wanted.size() - 1; i >= 0; --i) {
        if (m_wanted[i].name == portName)
            m_wanted.removeAt(i);
    }
    bool closed = false;
    for (auto it = m_ports.begin(); it != m_ports.end();) {
        if ((*it)->name == portName) {
            try {
                if ((*it)->in && (*it)->in->isPortOpen())
                    (*it)->in->closePort();
            } catch (...) {}
            (*it)->in.reset();
            it = m_ports.erase(it);
            closed = true;
        } else {
            ++it;
        }
    }
    if (closed) {
        qCInfo(lcDevices) << "MidiControlManager: closed port" << portName
                          << "--" << m_ports.size() << "open";
        if (m_discardTxInputs) { m_discardTxInputs(); }
        emit portClosed();
    }
}

bool MidiControlManager::isOpen() const
{
    for (const auto& port : m_ports) {
        if (port->in && port->in->isPortOpen())
            return true;
    }
    return false;
}

bool MidiControlManager::isPortOpen(const QString& portName) const
{
    for (const auto& port : m_ports) {
        if (port->name == portName && port->in && port->in->isPortOpen())
            return true;
    }
    return false;
}

QStringList MidiControlManager::openPortNames() const
{
    QStringList names;
    for (const auto& port : m_ports) {
        if (port->in && port->in->isPortOpen())
            names << port->name;
    }
    return names;
}

// ── Parameter registry ──────────────────────────────────────────────────────

void MidiControlManager::registerParam(const MidiParam& param)
{
    m_paramIndex[param.id] = m_params.size();
    m_params.append(param);
}

const MidiParam* MidiControlManager::findParam(const QString& id) const
{
    auto it = m_paramIndex.find(id);
    if (it == m_paramIndex.end()) return nullptr;
    return &m_params[it.value()];
}

// ── Binding management ──────────────────────────────────────────────────────

void MidiControlManager::addBinding(const MidiBinding& binding)
{
    // Remove any existing binding for this param
    removeBinding(binding.paramId);
    m_bindings.append(binding);
    rebuildIndex();
}

void MidiControlManager::removeBinding(const QString& paramId)
{
    for (int i = m_bindings.size() - 1; i >= 0; --i) {
        if (m_bindings[i].paramId == paramId) {
            m_bindings.removeAt(i);
        }
    }
    rebuildIndex();
}

void MidiControlManager::clearBindings()
{
    m_bindings.clear();
    m_bindingIndex.clear();
    m_relativeCcEncodings.clear();
}

void MidiControlManager::rebuildIndex()
{
    m_bindingIndex.clear();
    QSet<QString> encKeys;   // build 1223
    for (int i = 0; i < m_bindings.size(); ++i) {
        m_bindingIndex[m_bindings[i].key()].append(i);
        encKeys.insert(encodingKey(m_bindings[i]));
    }

    // Preserve detected relative-CC encodings for bindings that still exist;
    // only drop entries whose binding was removed. Clearing the whole map here
    // would silently reset a working VFO lock on any unrelated Mapping-dialog
    // edit (toggling Invert/Relative or deleting some other binding all call
    // rebuildIndex()), re-opening the ambiguous-first-sample window far more
    // often than the intended once-per-connect.
    for (auto it = m_relativeCcEncodings.begin(); it != m_relativeCcEncodings.end();) {
        if (!encKeys.contains(it.key()))
            it = m_relativeCcEncodings.erase(it);
        else
            ++it;
    }
}

// Build 1223: the relative-CC encoding's key -- the device and the message.
QString MidiControlManager::encodingKey(const MidiBinding& b)
{
    return b.device + QLatin1Char('|') + QString::number(b.key());
}

// Build 1223: Windows names a port "<device> <n>", n its place in the list,
// which moves when another device comes or goes. A binding's device matches
// the port of that exact name; failing that (the number has moved), the
// same device without the number -- unless a port of the binding's exact
// name is open (then it is that other one, a second controller of the same
// kind).
namespace {
QString withoutPortNumber(const QString& name)
{
    int i = name.size();
    while (i > 0 && name.at(i - 1).isDigit())
        --i;
    if (i < name.size() && i > 0 && name.at(i - 1) == QLatin1Char(' '))
        return name.left(i - 1);
    return name;
}
} // namespace

bool MidiControlManager::deviceMatches(const QString& bindingDevice, const QString& device) const
{
    if (bindingDevice.isEmpty() || bindingDevice == device)
        return true;
    if (isPortOpen(bindingDevice))
        return false;
    return withoutPortNumber(bindingDevice) == withoutPortNumber(device);
}

int MidiControlManager::findBinding(quint32 key, const QString& device) const
{
    auto it = m_bindingIndex.constFind(key);
    if (it == m_bindingIndex.constEnd())
        return -1;
    int any = -1;
    for (int idx : it.value()) {
        const QString& d = m_bindings[idx].device;
        if (d.isEmpty()) {
            if (any < 0)
                any = idx;
            continue;
        }
        if (deviceMatches(d, device))
            return idx;
    }
    return any;
}

bool MidiControlManager::injectVfoCcForAutomation(int value)
{
    if (value < 0 || value > 127) {
        return false;
    }

    // Decode against a DEDICATED automation encoding, never the real binding
    // map. Building a synthetic binding (channel 0 / CC 0) would share
    // m_relativeCcEncodings[key()==0] with a real VFO knob learned on MIDI
    // channel 1 / CC 0 and could permanently mis-lock that operator's
    // controller. This path also mirrors dispatchRelativeCc's VFO branch
    // (accumulate + direction pulse) without touching per-binding state.
    const MidiRelativeCcDecodeResult result =
        decodeMidiRelativeCc(value, m_automationCcEncoding);
    m_automationCcEncoding = result.encoding;
    if (result.delta != 0) {
        accumulateRelativeStep(QStringLiteral("rx.tuneKnob"), result.delta);
        emit paramValueChanged(QStringLiteral("rx.tuneKnob"),
                               result.delta > 0 ? 1.0f : 0.0f);
    }
    return true;
}

// ── MIDI Learn ──────────────────────────────────────────────────────────────

void MidiControlManager::startLearn(const QString& paramId)
{
    m_learning = true;
    m_learnParamId = paramId;
    qCDebug(lcDevices) << "MidiControlManager: learning for" << paramId;
}

void MidiControlManager::cancelLearn()
{
    m_learning = false;
    m_learnParamId.clear();
    emit learnCancelled();
}

// ── RtMidi callback → Qt main thread ────────────────────────────────────────

void MidiControlManager::rtmidiCallback(double deltatime,
                                         std::vector<unsigned char>* message,
                                         void* userData)
{
    // Name this RtMidi backend thread once (#2554); it was created by CoreMIDI/ALSA/
    // WinMM, not us, and is the MIDI input path CW keyer timing is measured through.
    // A name can only be set from the thread itself; thread_local (not once_flag)
    // because each input port has its own thread.
    thread_local bool named = false;
    if (!named) {
        named = true;
        setCurrentThreadName("MidiIn");
    }

    if (!message || message->size() < 2) return;
    // Build 1223: userData is the port's entry.
    auto* port = static_cast<Port*>(userData);
    if (!port || !port->self) return;
    auto* self = port->self;
    const QString device = port->name;
    int status = (*message)[0];
    int data1 = (*message)[1];
    int data2 = message->size() > 2 ? (*message)[2] : 0;
    const quint64 traceId = nextCwTraceId();
    const quint64 callbackMs = cwTraceNowMs();
    const TxCoordinator::Request input = self->m_captureTxInput ? self->m_captureTxInput()
                                                              : TxCoordinator::Request{};

    if (lcCw().isDebugEnabled()) {
        qCDebug(lcCw).noquote().nospace()
            << "CW MIDI raw trace=" << traceId
            << " t=" << callbackMs << "ms"
            << " status=0x" << QString("%1").arg(status, 2, 16, QChar('0')).toUpper()
            << " data1=" << data1
            << " data2=" << data2
            << " rtDeltaMs=" << QString::number(deltatime * 1000.0, 'f', 3);
    }

    // Bridge to Qt main thread
    QMetaObject::invokeMethod(self, [self, status, data1, data2,
                                     traceId, callbackMs, deltatime, input, device]() {
        self->onMidiMessage(status, data1, data2, traceId, callbackMs, deltatime, input, device);
    }, Qt::QueuedConnection);
}

void MidiControlManager::onMidiMessage(int status, int data1, int data2,
                                       quint64 traceId, quint64 midiCallbackMs,
                                       double rtDeltaSeconds, const TxCoordinator::Request& input,
                                       const QString& device)
{
    const quint64 dispatchMs = cwTraceNowMs();
    int channel = status & 0x0F;
    int type = status & 0xF0;

    // Determine message type and normalized value
    MidiBinding::MsgType msgType;
    int number = data1;
    float normValue = 0.0f;

    if (type == 0xB0) {          // Control Change
        msgType = MidiBinding::CC;
        normValue = data2 / 127.0f;
    } else if (type == 0x90) {   // Note On
        msgType = MidiBinding::NoteOn;
        normValue = data2 > 0 ? 1.0f : 0.0f;
    } else if (type == 0x80) {   // Note Off
        msgType = MidiBinding::NoteOff;
        normValue = 0.0f;
    } else if (type == 0xE0) {   // Pitch Bend
        msgType = MidiBinding::PitchBend;
        number = -1;
        normValue = (data1 | (data2 << 7)) / 16383.0f;
    } else {
        return; // ignore other message types
    }

    if (lcCw().isDebugEnabled()) {
        qCDebug(lcCw).noquote().nospace()
            << "CW MIDI dispatch trace=" << traceId
            << " t=" << dispatchMs << "ms"
            << " queueLagMs=" << static_cast<qint64>(dispatchMs - midiCallbackMs)
            << " ch=" << (channel + 1)
            << " type=" << midiMsgTypeName(msgType)
            << " number=" << number
            << " norm=" << QString::number(normValue, 'f', 3)
            << " rtDeltaMs=" << QString::number(rtDeltaSeconds * 1000.0, 'f', 3);
    }

    emit midiActivity(channel, static_cast<int>(msgType), number,
                      static_cast<int>(normValue * 127));

    // MIDI Learn mode — capture this message as a binding
    if (m_learning) {
        if (msgType == MidiBinding::NoteOff) return; // ignore NoteOff during learn
        const MidiParam* learnParam = findParam(m_learnParamId);
        if (learnParam
            && learnParam->type == MidiParamType::Slider
            && msgType != MidiBinding::CC
            && msgType != MidiBinding::PitchBend) {
            // Touch-sensitive sliders/knobs can emit a NoteOn before their
            // movement CC.  Slider targets need continuous input, so wait for
            // the actual movement message instead of binding the touch sensor.
            return;
        }

        MidiBinding binding;
        binding.channel = channel;
        binding.msgType = msgType;
        binding.number = (msgType == MidiBinding::PitchBend) ? -1 : data1;
        binding.paramId = m_learnParamId;
        binding.device = device;   // build 1223: the controller it came from
        binding.inverted = false;
        binding.relative = isVfoTuneKnobParamId(binding.paramId)
                           && msgType == MidiBinding::CC;
        // Build 529: learning a knob again keeps its Progressive choice.
        binding.progressive = isProgressiveKnob(binding.paramId);
        for (const MidiBinding& was : m_bindings) {   // build 530: and its threshold
            if (was.paramId == binding.paramId)
                binding.progressiveRate = was.progressiveRate;
        }

        addBinding(binding);
        m_learning = false;
        qCDebug(lcDevices) << "MidiControlManager: learned" << binding.sourceDisplayName()
                 << "→" << m_learnParamId;
        emit learnCompleted(m_learnParamId, binding);
        m_learnParamId.clear();
        return;
    }

    // Normal dispatch — look up binding and route value
    // Build 1223: each lookup takes the binding learnt on this device first.
    quint32 key = MidiBinding{channel, msgType, number, {}, false}.key();
    int found = findBinding(key, device);

    // Try wildcard channel (-1 → 0xFF in key)
    if (found < 0) {
        quint32 wildKey = (0xFF << 16) | (msgType << 8) |
                          ((msgType == MidiBinding::PitchBend) ? 0xFF : (number & 0x7F));
        found = findBinding(wildKey, device);
    }

    // For Gate params (CW key): NoteOff must also match NoteOn bindings
    if (found < 0 && msgType == MidiBinding::NoteOff) {
        quint32 noteOnKey = MidiBinding{channel, MidiBinding::NoteOn, number, {}, false}.key();
        found = findBinding(noteOnKey, device);
        if (found < 0) {
            quint32 wildNoteOnKey = (0xFF << 16) | (MidiBinding::NoteOn << 8) | (number & 0x7F);
            found = findBinding(wildNoteOnKey, device);
        }
    }

    if (found < 0) return;

    const auto& binding = m_bindings[found];
    const bool cwBinding = isCwMomentaryParamId(binding.paramId);

    if (isVfoTuneKnobParamId(binding.paramId)
        && msgType != MidiBinding::CC
        && msgType != MidiBinding::PitchBend) {
        return;
    }

    // Relative knob mode: decode and accumulate. Learned VFO bindings auto-detect the
    // encoding from the first unit detent (1/127 two's-complement, 63/65 center-64;
    // see decodeMidiRelativeCc); other relative parameters use two's-complement.
    // MIDI Learn always marks a VFO CC binding relative, so the Tier-1/Tier-2 paths
    // below serve only legacy non-relative bindings; a binary 0/127 encoder learned
    // on the VFO decodes as two's-complement (0/127 is ambiguous with its +/-1; #4402).
    if (binding.relative && msgType == MidiBinding::CC) {
        dispatchRelativeCc(binding, data2);
        return;
    }

    // Backward-compat for VFO tune bindings not explicitly marked relative.
    //
    // Tier 1 — unit-step pulses (binary/Thetis convention and two's-complement unit CW):
    //   0   → CCW -1  (binary mode: 0 = CCW)
    //   1   → CW  +1  (two's-complement unit CW, kept for legacy encoders)
    //   127 → CW  +1  (binary/Thetis convention: 127 = CW)
    if (!binding.relative
        && isVfoTuneKnobParamId(binding.paramId)
        && msgType == MidiBinding::CC
        && (data2 == 0 || data2 == 1 || data2 == 127)) {
        int delta = (data2 == 0) ? -1 : 1;
        if (binding.inverted) delta = -delta;
        accumulateRelativeStep(binding.paramId, delta);
        emit paramValueChanged(binding.paramId, delta > 0 ? 1.0f : 0.0f);
        return;
    }

    // Tier 2 — center-64 encoding (MidiController Continuous, Behringer, Arturia):
    //   value - 64 = signed step count.  64 = neutral; 0/1/127 consumed by Tier 1.
    //
    // Intentionally swallows absolute-mode handling for VFO bindings: absolute
    // control of an endless dial is nonsensical, and routing any non-64 value
    // here keeps a single dial bound to the VFO knob doing useful work
    // regardless of which encoding the controller actually uses.
    if (!binding.relative
        && isVfoTuneKnobParamId(binding.paramId)
        && msgType == MidiBinding::CC
        && data2 != 64) {
        int delta = data2 - 64;
        if (binding.inverted) delta = -delta;
        accumulateRelativeStep(binding.paramId, delta);
        emit paramValueChanged(binding.paramId, delta > 0 ? 1.0f : 0.0f);
        return;
    }

    // ── Absolute mode: existing behavior ───────────────────────────────
    float value = binding.inverted ? (1.0f - normValue) : normValue;

    // Scale to parameter range
    const MidiParam* param = findParam(binding.paramId);
    if (param) {
        float scaled = param->rangeMin + value * (param->rangeMax - param->rangeMin);

        // For toggles: use > 0.5 threshold; for triggers: only fire on > 0.5
        if (param->type == MidiParamType::Toggle) {
            // Toggle on any rising edge (NoteOn press, CC value > 0.5).
            // Silently ignore falling edges (NoteOff, NoteOn vel=0, CC=0)
            // so the control doesn't revert to off the moment the button
            // is released.
            if (value < 0.5f) return;
            scaled = -1.0f;  // sentinel: MainWindow reads getter and flips (#502)
        } else if (param->type == MidiParamType::Trigger) {
            if (value < 0.5f) return; // only fire on press, not release
            scaled = 1.0f;
        } else if (param->type == MidiParamType::Gate) {
            // Gate: NoteOn vel>0 = key down (1.0), NoteOff or vel=0 = key up (0.0)
            // No toggling — direct follow of key state
            scaled = normValue > 0.0f ? 1.0f : 0.0f;
        }

        if (cwBinding && lcCw().isDebugEnabled()) {
            qCDebug(lcCw).noquote().nospace()
                << "CW MIDI binding trace=" << traceId
                << " t=" << cwTraceNowMs() << "ms"
                << " param=" << binding.paramId
                << " source=\"" << binding.sourceDisplayName() << "\""
                << " value=" << QString::number(value, 'f', 3)
                << " scaled=" << QString::number(scaled, 'f', 3)
                << " callbackLagMs=" << static_cast<qint64>(cwTraceNowMs() - midiCallbackMs);
        }

        // Don't call setter directly — may be on a worker thread while
        // setters access main-thread objects. Emit signal instead. (#502)
        emit paramActionTrace(binding.paramId, scaled, traceId, midiCallbackMs, dispatchMs, input);
    }

    emit paramValueChanged(binding.paramId, value);
}

void MidiControlManager::dispatchRelativeCc(const MidiBinding& binding, int value)
{
    int delta = 0;
    if (isVfoTuneKnobParamId(binding.paramId)) {
        MidiRelativeCcEncoding& encoding = m_relativeCcEncodings[encodingKey(binding)];
        const MidiRelativeCcDecodeResult result = decodeMidiRelativeCc(value, encoding);
        encoding = result.encoding;
        delta = result.delta;
    } else {
        delta = relativeCcDelta(value);
    }

    if (binding.inverted) {
        delta = -delta;
    }
    if (delta == 0) {
        return;
    }

    accumulateRelativeStep(binding.paramId, delta);
    emit paramValueChanged(binding.paramId, delta > 0 ? 1.0f : 0.0f);
}

// ── Relative knob coalescing ───────────────────────────────────────────────
// Called every 20ms. VFO tuning is emitted as exact accumulated detents.
// Other relative controls keep the legacy density-based acceleration:
//   Slow  (≤2 events/window): ÷2 rate — halve steps for fine control
//   Medium (3-6):              1:1 — normal rate
//   Fast   (>6):               4× — multiply steps for rapid changes

void MidiControlManager::accumulateRelativeStep(const QString& paramId, int delta)
{
    auto& accum = m_relativeAccum[paramId];
    accum.steps += delta;
    accum.eventCount++;
    accum.lastEventMs = QDateTime::currentMSecsSinceEpoch();

    if (!m_relativeTimer->isActive())
        m_relativeTimer->start();
}

// ANAN fork build 529 (operator, 19.11: "a progressive tuning step for the
// MIDI VFO knobs, switched on for each knob separately"). Thetis has none
// (its MIDI wheel has a fixed "wheel updates per step" sensitivity, two
// values and a toggle); piHPSDR made its VFO knob "progressive" in 2025 (its
// source was not at hand). This is the law of a transceiver's dial:
//  - the turning rate, in detents per second, is measured between the 20 ms
//    flushes that carry steps, and smoothed over about three of them;
//  - (build 536: the two following points are one smooth curve now, see
//    the function) up to slowRate one detent is one step -- slow turning stays exact
//    (build 530: slowRate is the knob's own setting, MidiBinding::
//    progressiveRate -- a 24-detent knob and a 400-pulse encoder turn at
//    very different pulse rates);
//  - above it the multiplier grows as (rate / slowRate)^2, to kMaxMultiplier;
//  - a pause (kPauseMs) or a change of direction starts again from one step
//    per detent, so stopping on a signal and stepping back never overshoots.
// The fraction of a step the multiplier leaves is carried to the next flush.
int MidiControlManager::progressiveSteps(RelativeAccum& a, int steps, qint64 nowMs, double slowRate)
{
    const double kSlowRate = std::max(1.0, slowRate);   // pulses / s: exact below this
    constexpr double kMaxMultiplier = 20.0;
    constexpr qint64 kPauseMs = 250;
    constexpr double kSmoothing = 0.35;       // weight of the newest measurement

    const int direction = steps > 0 ? 1 : -1;
    const qint64 sinceMs = a.lastFlushMs > 0 ? nowMs - a.lastFlushMs : kPauseMs + 1;
    a.lastFlushMs = nowMs;
    if (sinceMs > kPauseMs || direction != a.direction) {
        a.rate = 0.0;
        a.carry = 0.0;
        a.direction = direction;
        return steps;   // the first detents after a pause or a reversal: exact
    }
    const double dtS = std::max<qint64>(sinceMs, 10) / 1000.0;
    const double measured = std::abs(steps) / dtS;
    a.rate += kSmoothing * (measured - a.rate);
    // ANAN fork build 536 (operator, 20.11: "the moment it goes over to the
    // higher speed is too noticeable -- make the approach to the threshold
    // bell-shaped"). The law was 1 below the threshold and (rate / slowRate)^2
    // above it: continuous, but with a corner at the threshold, and a rate
    // hovering there switched the growth on and off. Now one smooth curve
    // with no corner, sqrt(1 + x^4) for x = rate / slowRate: 1.00 at a
    // quarter of the threshold, 1.03 at half, 1.41 at it, then x^2 as before
    // (2.5 at 1.5x, 4.1 at 2x, 9 at 3x), to kMaxMultiplier.
    const double x = a.rate / kSlowRate;
    const double multiplier = std::min(kMaxMultiplier, std::sqrt(1.0 + x * x * x * x));
    const double wanted = steps * multiplier + a.carry;
    const int whole = static_cast<int>(wanted);   // towards zero
    a.carry = wanted - whole;
    return whole;
}

int MidiControlManager::progressiveKnobRate(const QString& paramId) const
{
    if (!isVfoTuneKnob(paramId))
        return 0;
    for (const MidiBinding& b : m_bindings) {
        if (b.paramId == paramId)
            return b.progressive ? std::clamp(b.progressiveRate, MidiBinding::kProgressiveRateMin,
                                              MidiBinding::kProgressiveRateMax)
                                 : 0;
    }
    return 0;
}

bool MidiControlManager::isProgressiveKnob(const QString& paramId) const
{
    if (!isVfoTuneKnob(paramId))
        return false;
    for (const MidiBinding& b : m_bindings) {
        if (b.paramId == paramId)
            return b.progressive;
    }
    return false;
}

void MidiControlManager::flushRelativeAccum()
{
    bool anyActive = false;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    for (auto it = m_relativeAccum.begin(); it != m_relativeAccum.end(); ++it) {
        auto& a = it.value();
        if (a.steps == 0 && (now - a.lastEventMs) > 100) continue;

        if (a.steps != 0) {
            int steps = a.steps;

            if (!isVfoTuneKnobParamId(it.key())) {
                // Apply acceleration based on event density in this 20ms window
                if (a.eventCount <= 2) {
                    // Slow: halve steps (skip if only 1 step and alternating)
                    if (steps == 1 || steps == -1) {
                        static int slowDivider = 0;
                        if (++slowDivider % 2 == 0) steps = 0;
                    }
                } else if (a.eventCount > 6) {
                    // Fast: 4× acceleration
                    steps *= 4;
                }
            } else if (const int slowRate = progressiveKnobRate(it.key()); slowRate > 0) {
                steps = progressiveSteps(a, steps, now, slowRate);   // builds 529, 530
            }
            // Medium (3-6 events): 1:1, no change

            if (steps != 0)
                emit relativeAction(it.key(), steps);

            a.steps = 0;
            a.eventCount = 0;
            anyActive = true;
        }

        // Keep timer alive if we had recent events
        if ((now - a.lastEventMs) < 100)
            anyActive = true;
    }

    if (!anyActive)
        m_relativeTimer->stop();
}

} // namespace AetherSDR

#endif // HAVE_MIDI
