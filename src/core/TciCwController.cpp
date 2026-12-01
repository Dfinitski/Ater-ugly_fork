#ifdef HAVE_WEBSOCKETS
#include "TciCwController.h"

#include "AppSettings.h"
#include "CwxLocalKeyer.h"
#include "LogManager.h"
#include "TciClient.h"
#include "TciProtocol.h"
#include "models/CwxModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR {

namespace {

constexpr int kTickMs = 20;
// The callsign part goes to the keyer this long before the prefix is
// estimated to end: early enough not to leave a gap, late enough for a
// cw_msg:call correction while the prefix is on the air.
constexpr double kCallsignLeadMs = 400.0;
// Thetis: DirectKeyerWatchdogMs.
constexpr int kKeyWatchdogMs = 3000;
// The transmitter selection (VFO B TX) and the TCI PTT wait at most this long.
constexpr double kStepTimeoutMs = 1500.0;
// The keyer still busy this long after the estimated end: taken as done.
constexpr double kStuckMs = 5000.0;
const char* const kDelayKey = "AnanTciCwMacrosDelay";

bool tciTrue(const QString& v)
{
    const QString s = v.trimmed().toLower();
    return s == QLatin1String("true") || s == QLatin1String("1");
}

bool tciBool(const QString& v, bool& out)
{
    const QString s = v.trimmed().toLower();
    if (s == QLatin1String("true") || s == QLatin1String("1")) { out = true; return true; }
    if (s == QLatin1String("false") || s == QLatin1String("0")) { out = false; return true; }
    return false;
}

bool tciInt(const QString& v, int& out)
{
    bool ok = false;
    const int n = v.trimmed().toInt(&ok);
    if (ok)
        out = n;
    return ok;
}

// "_" is an empty part (TCI 2.1, Thetis normalizeMessageField).
QString messageField(const QString& f)
{
    return f.trimmed() == QLatin1String("_") ? QString() : f;
}

} // namespace

TciCwController::TciCwController(RadioModel* model, Hooks hooks, QObject* parent)
    : QObject(parent)
    , m_model(model)
    , m_hooks(std::move(hooks))
{
    m_clock.start();
    m_tick.setInterval(kTickMs);
    m_tick.setTimerType(Qt::PreciseTimer);
    connect(&m_tick, &QTimer::timeout, this, &TciCwController::tick);
    m_keyRelease.setSingleShot(true);
    m_keyRelease.setTimerType(Qt::PreciseTimer);
    connect(&m_keyRelease, &QTimer::timeout, this, &TciCwController::releaseKeyerNow);
    m_keyWatchdog.setSingleShot(true);
    connect(&m_keyWatchdog, &QTimer::timeout, this, [this]() {
        if (m_keyDown && !m_keyReleasePending) {
            qCWarning(lcCat) << "TCI CW: keyer watchdog releasing a press with no release";
            releaseKeyerNow();
        }
    });
    m_delayMs = storedDelayMs();
}

TciCwController::~TciCwController() = default;

int TciCwController::storedDelayMs()
{
    return std::clamp(AppSettings::instance().value(QString::fromLatin1(kDelayKey), 0).toInt(), 0, 1000);
}

bool TciCwController::handles() const
{
    return m_model && !m_model->usesFlexCommandPlane();
}

bool TciCwController::handleCommand(TciClient* client, const QString& command)
{
    const int colon = command.indexOf(QLatin1Char(':'));
    const QString name = (colon < 0 ? command : command.left(colon)).trimmed().toLower();
    if (name != QLatin1String("cw_macros") && name != QLatin1String("cw_msg")
        && name != QLatin1String("cw_macros_stop") && name != QLatin1String("cw_terminal")
        && name != QLatin1String("keyer") && name != QLatin1String("cw_macros_delay")) {
        return false;
    }
    const QStringList args = colon < 0 ? QStringList()
                                       : command.mid(colon + 1).split(QLatin1Char(','));
    const bool noArgs = args.isEmpty() || (args.size() == 1 && args[0].trimmed().isEmpty());
    qCInfo(lcCat).noquote() << "TCI CW:" << command.left(200);

    if (name == QLatin1String("cw_macros")) {
        if (noArgs)
            return true;
        const int trxCount = m_hooks.trxCount ? std::max(1, m_hooks.trxCount()) : 1;
        const QString text = TciProtocol::cwMacrosTextFromArgs(args, trxCount);
        int rx = 0;
        if (!tciInt(args[0], rx))
            rx = 0;   // the index-less form
        if (text.trimmed().isEmpty() || rx < 0 || rx > 1)
            return true;
        macros(client, rx, text);
        return true;
    }
    if (name == QLatin1String("cw_msg")) {
        if (noArgs)
            return true;
        if (args.size() == 1) {
            correctCallsign(client, args[0]);
            return true;
        }
        int rx = 0;
        if (args.size() < 4 || !tciInt(args[0], rx) || rx < 0 || rx > 1)
            return true;
        message(client, rx, args[1], args[2], args.mid(3).join(QLatin1Char(',')));
        return true;
    }
    if (name == QLatin1String("cw_macros_stop")) {
        stop(client);
        return true;
    }
    if (name == QLatin1String("cw_terminal")) {
        // TCI 2.1: cw_terminal:trx,state; section 3.2 still shows the old
        // cw_terminal:state (receiver 0).
        if (noArgs) {
            if (m_hooks.reply)
                m_hooks.reply(client, QStringLiteral("cw_terminal:0,%1;").arg(m_terminal[0] ? "true" : "false"));
            return true;
        }
        int rx = 0;
        bool on = false;
        if (args.size() == 1) {
            if (!tciBool(args[0], on))
                return true;
        } else if (!tciInt(args[0], rx) || rx < 0 || rx > 1 || !tciBool(args[1], on)) {
            return true;
        }
        setTerminal(client, rx, on);
        return true;
    }
    if (name == QLatin1String("keyer")) {
        int rx = 0;
        if (args.size() < 2 || args.size() > 3 || !tciInt(args[0], rx) || rx < 0 || rx > 1)
            return true;
        // Fail closed (as cmdKeyer): anything but true / 1 is a release.
        const bool pressed = tciTrue(args[1]);
        int duration = 0;
        if (args.size() == 3 && !tciInt(args[2], duration))
            duration = 0;
        keyer(client, rx, pressed, std::max(0, duration));
        return true;
    }
    // cw_macros_delay
    if (noArgs) {
        if (m_hooks.reply)
            m_hooks.reply(client, QStringLiteral("cw_macros_delay:%1;").arg(m_delayMs));
        return true;
    }
    int ms = 0;
    if (!tciInt(args[args.size() == 1 ? 0 : 1], ms))
        return true;
    setDelay(ms);
    return true;
}

void TciCwController::clientGone(TciClient* client)
{
    if (!client)
        return;
    if (m_owner && m_owner == client) {
        m_terminal[0] = m_terminal[1] = false;
        stop(client);
    }
    if (m_pttOwner == client) {
        // TciServer drops a departing client's PTT itself.
        m_pttHeld = false;
        m_pttOwner.clear();
        m_pttReleaseAtMs = -1.0;
    }
}

// ── Commands ──────────────────────────────────────────────────────────────

void TciCwController::macros(TciClient* owner, int rx, const QString& raw)
{
    if (!tryAcquire(owner)) {
        qCInfo(lcCat) << "TCI CW: cw_macros ignored -- another client owns the CW";
        return;
    }
    if (m_keyDown) {
        qCInfo(lcCat) << "TCI CW: cw_macros ignored -- the TCI keyer is down";
        return;
    }
    Operation op;
    op.owner = owner;
    op.rx = rx;
    Part part;
    part.raw = raw;
    op.parts.append(part);
    enqueue(std::move(op));
}

void TciCwController::message(TciClient* owner, int rx, const QString& prefixArg,
                              const QString& callsignArg, const QString& suffixArg)
{
    if (!tryAcquire(owner)) {
        qCInfo(lcCat) << "TCI CW: cw_msg ignored -- another client owns the CW";
        return;
    }
    if (m_keyDown)
        return;
    const QString prefix = messageField(prefixArg);
    const QString suffix = messageField(suffixArg);
    int repeat = 1;
    QString base = parseCallsign(messageField(callsignArg), &repeat);
    if (base.trimmed().isEmpty())
        base = QStringLiteral("?");   // Thetis

    const int step = m_model ? m_model->cwxModel().speedStep() : 1;
    Operation op;
    op.owner = owner;
    op.rx = rx;
    op.callsignBase = base;
    op.callsignRepeat = repeat;
    int level = 0;
    // TCI 2.1 section 3.2.2: the parts joined with one space, not doubled.
    if (!prefix.trimmed().isEmpty()) {
        Part p;
        p.raw = prefix;
        p.startLevel = level;
        (void)TciProtocol::cwTextToKeyer(prefix, step, &level);
        op.parts.append(p);
    }
    {
        Part c;
        c.raw = repeatedCallsign(base, repeat);
        c.callsign = true;
        c.startLevel = level;
        c.leadingSpace = !op.parts.isEmpty() && !prefix.endsWith(QLatin1Char(' '));
        (void)TciProtocol::cwTextToKeyer(c.raw, step, &level);
        op.callsignIndex = op.parts.size();
        op.parts.append(c);
    }
    if (!suffix.trimmed().isEmpty()) {
        Part s;
        s.raw = suffix;
        s.startLevel = level;
        s.leadingSpace = !suffix.startsWith(QLatin1Char(' '));
        op.parts.append(s);
    }
    enqueue(std::move(op));
}

void TciCwController::correctCallsign(TciClient* owner, const QString& callsign)
{
    // Thetis UpdatePendingCallsign: the owner's message being sent, its
    // callsign not yet handed to the keyer.
    if (!isOwner(owner) || !m_active || m_active->callsignIndex < 0
        || m_active->next > m_active->callsignIndex) {
        qCInfo(lcCat) << "TCI CW: callsign correction ignored -- no message waiting for its callsign";
        return;
    }
    int repeat = 1;
    const QString base = parseCallsign(messageField(callsign), &repeat);
    if (base.trimmed().isEmpty())
        return;
    m_active->callsignBase = base;
    m_active->callsignRepeat = repeat;
    m_active->parts[m_active->callsignIndex].raw = repeatedCallsign(base, repeat);
    qCInfo(lcCat).noquote() << "TCI CW: callsign corrected to" << base;
}

void TciCwController::stop(TciClient* owner)
{
    if (m_owner && !isOwner(owner))
        return;   // Thetis: only the current owner stops
    abortAll("cw_macros_stop", true);
    if (m_model && m_model->hasRadioSideCwKeyer())
        m_model->cwxModel().clearBuffer();   // Thetis: CWXForm.AbortSending, always
}

void TciCwController::setTerminal(TciClient* owner, int rx, bool on)
{
    if (on) {
        if (!tryAcquire(owner))
            return;
    } else if (m_owner && !isOwner(owner)) {
        return;
    }
    m_terminal[rx] = on;
    qCInfo(lcCat) << "TCI CW: terminal mode" << (on ? "on" : "off") << "for trx" << rx;
    if (m_hooks.reply)
        m_hooks.reply(owner, QStringLiteral("cw_terminal:%1,%2;").arg(rx).arg(on ? "true" : "false"));
    if (!on && m_pttHeld && m_pttRx == rx && !m_active) {
        // Idle in terminal mode: the transmitter goes down now (Thetis).
        m_pttReleaseAtMs = nowMs();
    }
    releaseOwnershipIfIdle();
    ensureTicking();
}

void TciCwController::keyer(TciClient* owner, int rx, bool pressed, int durationMs)
{
    if (!m_model)
        return;
    if (pressed) {
        if (!tryAcquire(owner))
            return;
        if (m_active || !m_queue.empty())
            return;   // Thetis: no direct key under a macro
        if (m_keyReleasePending)
            releaseKeyerNow();
        if (m_keyDown)
            return;
        if (!cwModeOk()) {
            releaseOwnershipIfIdle();
            return;
        }
        Q_UNUSED(rx);   // the key is the transmitter's, wherever it is
        m_model->sendCwKey(true);
        m_keyDown = true;
        m_keyReleasePending = false;
        m_keyPressedAtMs = nowMs();
        m_keyWatchdog.start(kKeyWatchdogMs);
        return;
    }
    if (m_owner && !isOwner(owner))
        return;
    if (!m_keyDown)
        return;
    // TCI 2.1: on a release arg3 is how long the key was held -- the release
    // is put that long after the press (Thetis scheduleKeyerReleaseLocked),
    // so the client's timing survives the network.
    const double releaseAt = m_keyPressedAtMs + durationMs;
    const double remaining = releaseAt - nowMs();
    if (remaining <= 0.5) {
        releaseKeyerNow();
        return;
    }
    m_keyReleasePending = true;
    m_keyRelease.start(static_cast<int>(std::lround(remaining)));
}

void TciCwController::setDelay(int ms)
{
    // Thetis: CWXForm.PTTDelayMs = Max(0, delay); the spec gives 10..1000.
    m_delayMs = std::clamp(ms, 0, 1000);
    auto& st = AppSettings::instance();
    st.setValue(QString::fromLatin1(kDelayKey), QString::number(m_delayMs));
    st.save();
    if (m_hooks.broadcast)
        m_hooks.broadcast(QStringLiteral("cw_macros_delay:%1;").arg(m_delayMs));
}

// ── The run ───────────────────────────────────────────────────────────────

void TciCwController::enqueue(Operation op)
{
    m_queue.push_back(std::move(op));
    ensureTicking();
    tick();
}

void TciCwController::ensureTicking()
{
    if (!m_tick.isActive())
        m_tick.start();
}

void TciCwController::tick()
{
    const double now = nowMs();

    fireCallsignEvents(now, false);

    if (!m_active) {
        // A held PTT goes down when it is due (end of a text + hang, or the
        // terminal mode switched off), unless more text is waiting.
        if (m_pttHeld && m_queue.empty() && !terminalOn(m_pttRx)
            && m_pttReleaseAtMs >= 0.0 && now >= m_pttReleaseAtMs) {
            releasePttNow();
        }
        if (!m_queue.empty() && !m_keyDown) {
            startNext();
            return;
        }
        if (m_queue.empty() && !m_keyDown && !m_pttHeld && m_callsignEvents.empty())
            m_tick.stop();
        return;
    }

    switch (m_phase) {
    case Phase::SelectTx:
        if (m_selectDone || now >= m_phaseDeadlineMs) {
            if (m_selectDone && !m_selectOk) {
                qCWarning(lcCat) << "TCI CW: transmitter for trx" << m_active->rx
                                 << "could not be selected -- the text is dropped";
                abortAll("no transmitter", false);
                return;
            }
            afterTxSelected();
        }
        return;
    case Phase::WaitPtt:
        if ((m_hooks.pttOnAir && m_hooks.pttOnAir(m_pttOwner)) || now >= m_phaseDeadlineMs) {
            m_phase = Phase::Delay;
            m_delayUntilMs = now + m_delayMs;
        }
        return;
    case Phase::Delay:
        if (now >= m_delayUntilMs)
            m_phase = Phase::Sending;
        else
            return;
        [[fallthrough]];
    case Phase::Sending:
    case Phase::Draining:
        break;
    }

    if (!cwModeOk()) {
        abortAll("the transmitter left CW", true);
        return;
    }
    if (m_phase == Phase::Sending)
        sendDueParts();
    if (!m_active)
        return;
    if (m_active->sentAny && m_model && m_model->cwxTextPending())
        m_active->sawBusy = true;

    if (m_phase != Phase::Draining)
        return;

    // All of it is with the keyer and more is waiting for the same
    // transmitter: the next operation goes on right behind it (the keyer
    // appends; no gap, no unkey). Its callsign_send stays due at its own
    // time. For the other transmitter it waits for the end (Thetis).
    if (!m_queue.empty() && m_queue.front().rx == m_active->rx) {
        m_active.reset();
        startNext();
        return;
    }

    // cw_macros_empty (terminal mode): the last character of the queue starts.
    if (terminalOn(m_active->rx) && !m_active->emptyNotified && m_queue.empty()
        && now >= m_active->lastCharStartMs) {
        m_active->emptyNotified = true;
        if (m_hooks.broadcast)
            m_hooks.broadcast(QStringLiteral("cw_macros_empty:%1;").arg(m_active->rx));
    }

    const bool keyerBusy = m_model && m_model->cwxTextPending();
    if (keyerBusy)
        m_active->sawBusy = true;
    // The keyer ran dry before the estimate: the estimate was late. Only
    // when the delivery count was seen busy for this text at all.
    if (m_active->sawBusy && !keyerBusy && now >= m_active->lastSendMs + 300.0 && now < m_estEndMs)
        m_estEndMs = now;
    if (now >= m_estEndMs && (!keyerBusy || now >= m_estEndMs + kStuckMs))
        completeActive();
}

void TciCwController::startNext()
{
    m_active = std::move(m_queue.front());
    m_queue.pop_front();
    if (!m_active->owner) {
        m_active.reset();   // its client is gone
        releaseOwnershipIfIdle();
        return;
    }
    m_phase = Phase::SelectTx;
    m_phaseDeadlineMs = nowMs() + kStepTimeoutMs;
    m_selectDone = false;
    m_selectOk = false;
    const quint64 gen = ++m_selectGen;
    if (!m_hooks.selectTx) {
        m_selectDone = true;
        m_selectOk = true;
    } else {
        const QPointer<TciCwController> self(this);
        m_hooks.selectTx(m_active->rx, [self, gen](bool ok) {
            if (!self || gen != self->m_selectGen)
                return;
            self->m_selectDone = true;
            self->m_selectOk = ok;
        });
    }
    tick();
}

void TciCwController::afterTxSelected()
{
    if (!cwModeOk()) {
        qCWarning(lcCat) << "TCI CW: the transmitter is not in CW -- the text is dropped";
        abortAll("not CW", false);
        return;
    }
    // Build 922 (operator, 30.11: "the microphone goes out together with the
    // macro, and about a second passes between the transmitter coming up and
    // the macro starting -- there should be only the RF Delay"). The TCI PTT
    // held here for cw_macros_delay and the terminal mode was the client's
    // trx:rx,true -- the voice transmitter, microphone included -- and the
    // wait for it to be confirmed on the air ran to its 1.5 s timeout. The
    // program's CW keyer keys the transmitter itself, with the RF Delay
    // (Radio Setup) before the first element, as the CW applet's own text, so
    // no PTT is held: cw_macros_delay is kept and answered, not applied.
    const bool wantPtt = false;
    if (wantPtt && m_pttHeld) {
        m_pttReleaseAtMs = -1.0;
        m_phase = Phase::Sending;   // the transmitter is already up
    } else if (wantPtt && m_hooks.setPtt && m_model && !m_model->isRadioTransmitting()) {
        // Thetis: TCIPTT for the terminal mode, the CWX PTT for the delay.
        m_pttHeld = true;
        m_pttRx = m_active->rx;
        m_pttOwner = m_active->owner;
        m_pttReleaseAtMs = -1.0;
        m_hooks.setPtt(m_pttOwner, m_pttRx, true);
        m_phase = Phase::WaitPtt;
        m_phaseDeadlineMs = nowMs() + kStepTimeoutMs;
    } else {
        m_phase = Phase::Sending;
    }
    tick();
}

void TciCwController::sendDueParts()
{
    if (!m_active || !m_model)
        return;
    const int step = m_model->cwxModel().speedStep();
    while (m_active && m_active->next < m_active->parts.size()) {
        const double now = nowMs();
        Part& part = m_active->parts[m_active->next];
        if (part.callsign && m_estEndMs > now && m_estEndMs - now > kCallsignLeadMs)
            return;   // not yet: a correction may still come
        int level = part.startLevel;
        QString text = TciProtocol::cwTextToKeyer(part.raw, step, &level);
        // The joint's word gap in front: the program keyer counts a space at
        // the start of a text as the full gap after the previous letter.
        if (part.leadingSpace && !text.startsWith(QLatin1Char(' ')))
            text.prepend(QLatin1Char(' '));
        int lastCharMs = 0;
        const double duration = keyedMs(text, &lastCharMs);
        const bool fresh = m_estEndMs <= now;
        if (!TciProtocol::sendCwKeyerText(m_model, text, part.callsign ? "cw_msg callsign" : "cw text")) {
            abortAll("the keyer refused the text", m_active->sentAny);
            return;
        }
        const double start = fresh ? now + (m_pttHeld ? 10.0 : freshStartMs()) : m_estEndMs;
        m_estEndMs = start + duration;
        m_active->sentAny = true;
        m_active->lastSendMs = now;
        if (part.callsign) {
            m_active->callsignQueued = true;
            m_callsignEvents.push_back({m_estEndMs, m_active->callsignBase});
        }
        ++m_active->next;
        if (m_active->next >= m_active->parts.size()) {
            m_active->lastCharStartMs = m_estEndMs - lastCharMs;
            m_phase = Phase::Draining;
        }
    }
}

void TciCwController::completeActive()
{
    if (!m_active)
        return;
    fireCallsignEvents(nowMs(), true);   // the text is out
    const int rx = m_active->rx;
    m_active.reset();
    if (m_pttHeld) {
        if (terminalOn(rx) && m_pttRx == rx) {
            m_pttReleaseAtMs = -1.0;   // terminal mode: stays in TX
        } else {
            // The CW hang on the air before the PTT falls (the last element's
            // tail is still in the radio's buffer).
            m_pttReleaseAtMs = nowMs() + hangMs();
        }
    }
    releaseOwnershipIfIdle();
    ensureTicking();
}

void TciCwController::abortAll(const char* why, bool clearKeyer)
{
    qCInfo(lcCat) << "TCI CW: stopped --" << why;
    const bool hadText = (m_active && m_active->sentAny) || clearKeyer;
    m_queue.clear();
    m_active.reset();
    m_callsignEvents.clear();   // those callsigns did not go out
    ++m_selectGen;
    m_estEndMs = 0.0;
    if (hadText && m_model && m_model->hasRadioSideCwKeyer())
        m_model->cwxModel().clearBuffer();
    releaseKeyerNow();
    if (m_pttHeld)
        releasePttNow();
    releaseOwnershipIfIdle();
}

void TciCwController::fireCallsignEvents(double now, bool all)
{
    // callsign_send at the callsign part's estimated end. TCI 2.1: the final
    // callsign, corrections included, in lower case.
    while (!m_callsignEvents.empty() && (all || now >= m_callsignEvents.front().first)) {
        const QString call = m_callsignEvents.front().second.trimmed().toLower();
        m_callsignEvents.pop_front();
        if (m_hooks.broadcast)
            m_hooks.broadcast(QStringLiteral("callsign_send:%1;").arg(call));
    }
}

void TciCwController::releasePttNow()
{
    if (m_pttHeld && m_hooks.setPtt && m_pttOwner)
        m_hooks.setPtt(m_pttOwner, m_pttRx, false);
    m_pttHeld = false;
    m_pttOwner.clear();
    m_pttReleaseAtMs = -1.0;
}

void TciCwController::releaseKeyerNow()
{
    m_keyRelease.stop();
    m_keyWatchdog.stop();
    const bool wasDown = m_keyDown;
    m_keyDown = false;
    m_keyReleasePending = false;
    if (wasDown && m_model)
        m_model->sendCwKey(false);
    releaseOwnershipIfIdle();
}

// ── Ownership (Thetis: one client at a time) ──────────────────────────────

bool TciCwController::tryAcquire(TciClient* owner)
{
    if (!owner)
        return true;
    if (!m_owner || m_owner == owner) {
        m_owner = owner;
        return true;
    }
    return false;
}

bool TciCwController::isOwner(TciClient* owner) const
{
    return !owner || (m_owner && m_owner == owner);
}

void TciCwController::releaseOwnershipIfIdle()
{
    if (!anyTerminal() && !m_active && m_queue.empty() && !m_keyDown && !m_keyReleasePending)
        m_owner.clear();
}

// ── Helpers ───────────────────────────────────────────────────────────────

bool TciCwController::cwModeOk() const
{
    if (!m_model)
        return false;
    const SliceModel* tx = m_model->txSlice();
    if (!tx)
        return true;   // let the keyer decide
    const QString mode = tx->mode().trimmed().toUpper();
    return mode == QLatin1String("CW") || mode == QLatin1String("CWL") || mode == QLatin1String("CWU");
}

double TciCwController::keyedMs(const QString& keyerText, int* lastCharMs) const
{
    double ms = 0.0;
    int lastMs = 0;
    if (!m_model) {
        if (lastCharMs) *lastCharMs = 0;
        return 0.0;
    }
    const auto& cwx = m_model->cwxModel();
    const auto segs = CwxModel::expandSpeedModifiers(keyerText, cwx.speed(), cwx.speedStep());
    for (const auto& seg : segs) {
        const double unitMs = 1200.0 / std::clamp(seg.wpm, 5, 63);
        int units = 0;
        for (const auto& u : CwxLocalKeyer::keyingUnits(seg.text))
            units += u.second;
        ms += units * unitMs;
        for (int i = seg.text.size() - 1; i >= 0; --i) {
            if (seg.text[i].isSpace())
                continue;
            int charUnits = 0;
            for (const auto& u : CwxLocalKeyer::keyingUnits(QString(seg.text[i])))
                charUnits += u.second;
            if (charUnits > 0)
                lastMs = static_cast<int>(std::lround(charUnits * unitMs));
            break;
        }
    }
    if (lastCharMs)
        *lastCharMs = lastMs;
    return ms;
}

int TciCwController::hangMs()
{
    return std::clamp(AppSettings::instance().value(QStringLiteral("AnanHangTime"), 250).toInt(), 10, 1000);
}

int TciCwController::freshStartMs()
{
    // The MOX edge and the transmitter's RF delay before the first element.
    return 20 + std::clamp(AppSettings::instance().value(QStringLiteral("AnanRfDelayMs"), 25).toInt(), 1, 255);
}

QString TciCwController::parseCallsign(const QString& raw, int* repeat)
{
    // Thetis parseCallsignBase: "CALL$3" -- the callsign three times.
    int n = 1;
    QString call = raw.trimmed();
    const int dollar = call.lastIndexOf(QLatin1Char('$'));
    if (dollar > 0 && dollar < call.size() - 1) {
        bool ok = false;
        const int parsed = call.mid(dollar + 1).toInt(&ok);
        if (ok) {
            n = std::clamp(parsed, 1, 9);
            call = call.left(dollar).trimmed();
        }
    }
    if (repeat)
        *repeat = n;
    return call;
}

QString TciCwController::repeatedCallsign(const QString& base, int repeat)
{
    QStringList calls;
    for (int i = 0; i < std::max(1, repeat); ++i)
        calls << base.trimmed();
    return calls.join(QLatin1Char(' '));
}

} // namespace AetherSDR

#endif // HAVE_WEBSOCKETS
