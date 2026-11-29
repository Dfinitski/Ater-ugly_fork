#pragma once

#include <QString>
#include "TxCoordinator.h"

#include <functional>

namespace AetherSDR {

class RadioModel;
class SliceModel;

// Pure request/response handler for the SmartSDR CAT (Kenwood) protocol.
// No I/O — call processCommand() with one semicolon-delimited command (the
// semicolon itself is NOT included). Returns the response to send, or an
// empty string for set commands that produce no reply.
//
// Used by both SmartCatSession (TCP) and CatPort's PTY handler.
// AI mode (async pushes) is NOT handled here; that is a session-level concern.
class SmartCatProtocol {
public:
    explicit SmartCatProtocol(RadioModel* model,
                              int vfoA = 0, int vfoB = -1,
                              bool flexExtensions = true);
    // On client disconnect, tear down an active split (restore TX to slice A)
    // so it isn't left applied on the radio.
    ~SmartCatProtocol();
    SmartCatProtocol(const SmartCatProtocol&) = delete;
    SmartCatProtocol& operator=(const SmartCatProtocol&) = delete;

    QString processCommand(const QString& cmd);

    // ANAN fork build 886: what CAT reaches only through the GUI -- set by
    // MainWindow (all CAT runs on the GUI thread, CatPort). bandStep: the
    // slice one amateur band up (+1) or down (-1), with the band memory, as
    // the band buttons; false = not done. filterPreset: setIndex >= 0 presses
    // the slice flag's filter preset button of that index (returns it, or -1
    // when there is no such button); setIndex < 0 returns the lit preset's
    // index, -1 for none (a variable filter), -2 when there is no flag.
    struct GuiHooks {
        std::function<bool(int sliceId, int direction)> bandStep;
        std::function<int(int sliceId, int setIndex)> filterPreset;
    };
    static void setGuiHooks(const GuiHooks& hooks);

    void setVfoA(int idx)            { m_vfoA = idx; }
    void setVfoB(int idx)            { m_vfoB = idx; }
    int  vfoA() const                { return m_vfoA; }
    int  vfoB() const                { return m_vfoB; }

    void setFlexExtensions(bool on)  { m_flexExtensions = on; }
    bool flexExtensions() const      { return m_flexExtensions; }

    // ANAN port (build 192): the Thetis dialect — the TS-2000 base (ID019) plus
    // Thetis' own ZZ set (Console/CAT/CATCommands.cs, CATStructs.xml), so a
    // logger set up for Thetis / PowerSDR works unchanged. Implies ZZ commands.
    void setThetisDialect(bool on)   { m_thetis = on; if (on) m_flexExtensions = true; }
    bool thetisDialect() const       { return m_thetis; }

    // AI state: set by the session when AI enable/disable commands arrive.
    // processCommand() reads this for AI query responses (AI; / ZZAI;).
    bool aiEnabled() const           { return m_aiEnabled; }
    void setAiEnabled(bool on)       { m_aiEnabled = on; }
    // ANAN fork build 895: the Kenwood AI level as set (AI1 / AI2 / AI3), for
    // the AI; answer.
    void setAiLevel(int level)       { m_aiLevel = level; }
    // Build 895: the slices the session's auto-information push reports.
    SliceModel* catSliceA() const    { return sliceA(); }
    SliceModel* catSliceB() const    { return sliceB(); }

    // PTT safety: release transmit if this protocol instance asserted it.
    // Call from the session's onDisconnected() / dtor so an abrupt client
    // drop cannot deliver queued key-on. Closes this producer lifetime even
    // when no PTT was admitted; cleanup affects only our original request.
    void releasePtt();

    // Public helpers used by SmartCatSession's AI push
    static QString freqField(double mhz);
    static QString modeToKenwood(const QString& ssdrMode);
    static QString modeToZZ(const QString& ssdrMode);
    static QString freeDvModeFor(const QString& currentMode, const QStringList& modeList);

private:
    // ── Frequency / Mode ────────────────────────────────────────────────────
    QString cmdFA(const QString& arg);
    QString cmdFB(const QString& arg);
    QString cmdMD(const QString& arg);
    QString cmdZZMD(const QString& arg);
    QString cmdZZME(const QString& arg);
    QString cmdIF();
    QString cmdZZIF();
    QString cmdFT(const QString& arg);
    QString cmdZZSW(const QString& arg);
    QString cmdFR(const QString& arg);
    QString cmdTX(const QString& arg);
    QString cmdRX();
    QString cmdID();
    QString cmdPS();
    QString cmdSM(const QString& arg);
    QString cmdZZSM(const QString& arg);

    // ── Audio gain / pan / mute ─────────────────────────────────────────────
    QString cmdAG(const QString& arg);
    QString cmdZZAG(const QString& arg);
    QString cmdZZLA(const QString& arg);   // build 842
    QString cmdZZLE(const QString& arg);
    QString cmdZZLB(const QString& arg);
    QString cmdZZLF(const QString& arg);
    QString cmdZZMA(const QString& arg);
    QString cmdZZMB(const QString& arg);

    // ── AGC ─────────────────────────────────────────────────────────────────
    QString cmdGT(const QString& arg);
    QString cmdZZGT(const QString& arg);
    QString cmdZZAR(const QString& arg);
    QString cmdZZAS(const QString& arg);

    // ── RF Power / Mic Gain ─────────────────────────────────────────────────
    QString cmdPC(const QString& arg);
    QString cmdZZPC(const QString& arg);
    QString cmdZZMG(const QString& arg);

    // ── RIT ─────────────────────────────────────────────────────────────────
    QString cmdRG(const QString& arg);
    QString cmdZZRG(const QString& arg);
    QString cmdRC();
    QString cmdZZRC();
    QString cmdRD(const QString& arg);
    QString cmdZZRD(const QString& arg);
    QString cmdRU(const QString& arg);
    QString cmdZZRU(const QString& arg);
    QString cmdRT(const QString& arg);
    QString cmdZZRT(const QString& arg);
    QString cmdZZRW(const QString& arg);
    QString cmdZZRY(const QString& arg);

    // ── XIT ─────────────────────────────────────────────────────────────────
    QString cmdXT(const QString& arg);
    QString cmdZZXG(const QString& arg);
    QString cmdZZXC();
    QString cmdZZXS(const QString& arg);

    // ── CW ──────────────────────────────────────────────────────────────────
    QString cmdKS(const QString& arg);
    QString cmdPT(const QString& arg);
    QString cmdKY(const QString& arg);

    // ── Noise Blanker / Noise Reduction ─────────────────────────────────────
    QString cmdNB(const QString& arg);
    QString cmdNL(const QString& arg);
    QString cmdNR(const QString& arg);
    QString cmdNT(const QString& arg);
    QString cmdRL(const QString& arg);
    QString cmdZZNL(const QString& arg);
    QString cmdZZNR(const QString& arg);

    // ── DSP Filter (SL / SH / FW / ZZFI / ZZFJ) ────────────────────────────
    QString cmdSL(const QString& arg);
    QString cmdSH(const QString& arg);
    QString cmdFW(const QString& arg);
    QString cmdZZFI(const QString& arg);
    QString cmdZZFJ(const QString& arg);

    // ── Squelch ──────────────────────────────────────────────────────────────
    QString cmdSQ(const QString& arg);

    // ── RF / Mic / Attenuator / Preamp ───────────────────────────────────────
    QString cmdMG(const QString& arg);
    QString cmdRA(const QString& arg);
    QString cmdPA(const QString& arg);

    // ── Meter / Status stubs ─────────────────────────────────────────────────
    QString cmdRM(const QString& arg);
    QString cmdLK(const QString& arg);
    QString cmdTY(const QString& arg);
    QString cmdBY(const QString& arg);

    // ── VFO step ─────────────────────────────────────────────────────────────
    QString cmdUP(const QString& arg);
    QString cmdDN(const QString& arg);

    // ── Opposite IF (VFO B status) ───────────────────────────────────────────
    QString cmdOI();

    // ── Misc ─────────────────────────────────────────────────────────────────
    QString cmdZZBI(const QString& arg);
    QString cmdZZDE(const QString& arg);
    QString cmdZZFR(const QString& arg);
    // Split mechanism (manager-free): reuse the operator-configured VFO B slice if
    // present; else NOT_ENABLED ("?;"). Dedicated-TX-slice creation on a genuine
    // single-VFO port (the SmartSDR-for-Windows behavior) is deferred to the
    // slice-management consolidation.
    QString enableSplit();
    QString disableSplit();
    void    teardownSplit();
    // Shared read/set for the three split toggles (FT / ZZSW / ZZFT): read form
    // (empty or "?") returns "<prefix><0|1>"; "1"/"0" enable/disable; anything else
    // → "?;" (never silently disables on a malformed arg).
    QString splitCommand(const QString& prefix, const QString& arg);

    QString processCommandImpl(const QString& cmd);
    // ANAN fork build 885 (operator, 28.11: "users sometimes report CAT
    // errors -- go through the TS-2000 dialect, then Thetis'"): the TS-2000
    // and Thetis dialects answer the Kenwood commands in the Kenwood formats
    // Thetis itself uses (CATCommands.cs / CATStructs.xml); the Flex dialect
    // keeps the SmartSDR CAT ones.
    [[nodiscard]] bool kenwoodStrict() const { return !m_flexExtensions || m_thetis; }
    QString kenwoodIF(SliceModel* s, const QString& prefix);
    QString cmdPR(const QString& arg);
    QString bandStep(int direction);                                  // build 886
    QString thetisFilterPreset(SliceModel* s, const QString& name, const QString& arg);
    // Thetis ZZ commands (name = "ZZxx", arg = the rest). Unknown -> "?;".
    QString processThetisZZ(const QString& name, const QString& arg);
    QString thetisIF();
    QString thetisTune(const QString& arg);

    SliceModel* sliceA() const;
    SliceModel* sliceB() const;

    static QString kenwoodToSSDR(QChar c);
    static QString zzToSSDR(const QString& two);

    RadioModel* m_model;
    TxCoordinator::Producer m_txProducer;
    TxCoordinator::Request m_pttRequest;
    TxCoordinator::Request m_cwxRequest;
    int         m_vfoA{0};
    int         m_vfoB{-1};
    bool        m_flexExtensions{true};
    bool        m_thetis{false};
    bool        m_weTuned{false};   // ZZTU1 from this client started a tune
    bool        m_aiEnabled{false};
    int         m_aiLevel{0};   // build 895
    // Reported split state (this client's intent). Set SYNCHRONOUSLY in
    // enableSplit/teardownSplit because setTxSlice() updates the slice's TX flag
    // only asynchronously (radio status echo); a model-derived read would be stale
    // in the window right after enable/disable.
    bool        m_splitEnabled{false};
    // True only when WE moved TX onto VFO B, so a disconnect undoes only our own
    // split — never an operator's or another client's.
    bool        m_weEngagedSplit{false};
    bool        m_rxVfoB{false};   // false = VFO A is the RX VFO. FR selector echo only:
                                   // intentionally does NOT swap VFOs (SmartSDR-Mac parity).
};

} // namespace AetherSDR
