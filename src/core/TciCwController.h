#pragma once
#ifdef HAVE_WEBSOCKETS

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <deque>
#include <functional>
#include <optional>
#include <utility>

namespace AetherSDR {

class RadioModel;
class TciClient;

// ANAN fork build 915 (operator, 30.11: "what is missing and Thetis has --
// connect it carefully, the same way; better with errors than not at all").
// The TCI CW commands on a radio whose text keyer is this program's own (ANAN,
// Hermes-Lite 2; not the Flex command plane), after Thetis' TCICWController
// (TCIServer.cs):
//   cw_macros:trx,text          -- an operation of one part;
//   cw_msg:trx,prefix,call,sfx  -- three parts; the callsign part is handed to
//                                  the keyer only just before the prefix ends,
//                                  so cw_msg:call (one argument) can still
//                                  correct it, as Thetis' UpdatePendingCallsign;
//   callsign_send:call          -- when the callsign is out (lower case);
//   cw_terminal:trx,state       -- terminal mode (build 922: no TCI PTT is
//                                  held -- it was the voice transmitter, the
//                                  microphone on the air with the CW);
//   cw_macros_empty:trx         -- terminal mode: the last character starts;
//   cw_macros_delay:ms          -- stored and answered; build 922: not applied,
//                                  the keyer's own RF Delay is the lead;
//   keyer:trx,state,duration    -- the release at press + duration (Thetis'
//                                  scheduler), a 3 s watchdog on a press;
//   cw_macros_stop              -- everything stops.
// One client owns the CW at a time (Thetis' owner); trx picks the transmitter
// (Thetis: VFO B TX for receiver 2).
// Where Thetis watches the CWX queue, this keyer reports no progress per
// character: when a part ends is estimated from the keying units and the
// speed (CwxLocalKeyer::keyingUnits), corrected by the CWX delivery count
// (RadioModel::cwxTextPending). The notifications can be some tens of ms off.
// GUI thread (TciServer's and RadioModel's).
class TciCwController : public QObject {
    Q_OBJECT

public:
    struct Hooks {
        std::function<void(const QString&)> broadcast;              // to every client
        std::function<void(TciClient*, const QString&)> reply;       // to one client
        std::function<void(TciClient*, int, bool)> setPtt;           // as trx:rx,on from it
        std::function<bool(TciClient*)> pttOnAir;                    // its TCI PTT is keyed
        std::function<void(int, std::function<void(bool)>)> selectTx;// TX on that receiver
        std::function<int()> trxCount;                               // receivers advertised
    };

    TciCwController(RadioModel* model, Hooks hooks, QObject* parent = nullptr);
    ~TciCwController() override;

    // Whether this radio's CW goes through here (not a Flex).
    bool handles() const;
    // A TCI command, original case; true when it was a CW command taken here.
    bool handleCommand(TciClient* client, const QString& command);
    void clientGone(TciClient* client);

    static int storedDelayMs();

private:
    enum class Phase { SelectTx, WaitPtt, Delay, Sending, Draining };

    struct Part {
        QString raw;              // TCI text of the part
        bool leadingSpace{false}; // word gap before it (a joint of cw_msg)
        bool callsign{false};
        int startLevel{0};        // '>' / '<' speed level at its start
    };
    struct Operation {
        QPointer<TciClient> owner;
        int rx{0};
        QVector<Part> parts;
        int next{0};
        int callsignIndex{-1};
        QString callsignBase;
        int callsignRepeat{1};
        bool callsignQueued{false};
        bool emptyNotified{false};
        double lastCharStartMs{0.0};
        double lastSendMs{0.0};
        bool sentAny{false};
        bool sawBusy{false};      // the CWX delivery count showed this text queued
    };

    void macros(TciClient* owner, int rx, const QString& raw);
    void message(TciClient* owner, int rx, const QString& prefix, const QString& callsign,
                 const QString& suffix);
    void correctCallsign(TciClient* owner, const QString& callsign);
    void stop(TciClient* owner);
    void setTerminal(TciClient* owner, int rx, bool on);
    void keyer(TciClient* owner, int rx, bool pressed, int durationMs);
    void setDelay(int ms);

    void enqueue(Operation op);
    void tick();
    void startNext();
    void afterTxSelected();
    void sendDueParts();
    void completeActive();
    void abortAll(const char* why, bool clearKeyer);
    void fireCallsignEvents(double now, bool all);
    void releasePttNow();
    void releaseKeyerNow();
    void ensureTicking();

    bool tryAcquire(TciClient* owner);
    bool isOwner(TciClient* owner) const;
    void releaseOwnershipIfIdle();
    bool anyTerminal() const { return m_terminal[0] || m_terminal[1]; }
    bool terminalOn(int rx) const { return rx >= 0 && rx < 2 && m_terminal[rx]; }

    bool cwModeOk() const;
    double nowMs() const { return static_cast<double>(m_clock.elapsed()); }
    double keyedMs(const QString& keyerText, int* lastCharMs) const;
    static int hangMs();
    static int freshStartMs();
    static QString parseCallsign(const QString& raw, int* repeat);
    static QString repeatedCallsign(const QString& base, int repeat);

    RadioModel* m_model{nullptr};
    Hooks m_hooks;
    QElapsedTimer m_clock;
    QTimer m_tick;

    std::deque<Operation> m_queue;
    std::optional<Operation> m_active;
    Phase m_phase{Phase::SelectTx};
    double m_phaseDeadlineMs{0.0};
    double m_delayUntilMs{0.0};
    quint64 m_selectGen{0};
    bool m_selectDone{false};
    bool m_selectOk{false};
    double m_estEndMs{0.0};            // the queued text ends (estimate)
    // callsign_send due: (estimated end of the callsign part, callsign).
    std::deque<std::pair<double, QString>> m_callsignEvents;

    bool m_terminal[2]{false, false};
    QPointer<TciClient> m_owner;

    bool m_pttHeld{false};
    int m_pttRx{0};
    QPointer<TciClient> m_pttOwner;
    double m_pttReleaseAtMs{-1.0};     // < 0: not scheduled

    bool m_keyDown{false};
    bool m_keyReleasePending{false};
    double m_keyPressedAtMs{0.0};
    QTimer m_keyRelease;
    QTimer m_keyWatchdog;

    int m_delayMs{0};
};

} // namespace AetherSDR

#endif // HAVE_WEBSOCKETS
