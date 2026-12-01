#ifdef HAVE_WEBSOCKETS
#include "TciProtocol.h"
#include "AppSettings.h"
#include "LogManager.h"
#include "TciRoutingState.h"
#include "TciTrxMap.h"
#include "core/backends/RadioCapabilities.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/PanadapterModel.h"
#include "models/TransmitModel.h"
#include "models/TxController.h"
#include "models/EqualizerModel.h"
#include "models/SpotModel.h"
#include "models/DaxIqModel.h"
#include "core/backends/anan/AnanUiState.h"
#include "gui/AnanRxDspStore.h"   // build 914: an ANAN receiver's NR state (header only)

#include <QList>
#include <QMetaObject>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace AetherSDR {

namespace {

// The level the operator hears, which a control surface's AF dial mirrors;
// RadioModel holds the one rule. Without a model, the PC sink's saved level.
int activeOutputVolumePercent(const RadioModel* model)
{
    return model ? model->activeOutputVolumePercent()
                 : AppSettings::instance()
                       .value(QStringLiteral("MasterVolume"), QStringLiteral("1")).toInt();
}

}  // namespace

int TciProtocol::tciTrxForSlice(RadioModel* model, const SliceModel* slice)
{
    if (!model || !slice)
        return 0;
    const auto slices = model->slices();
    const int index = slices.indexOf(const_cast<SliceModel*>(slice));
    return index >= 0 ? index : slice->sliceId();
}

bool TciProtocol::transmitPermitted(const RadioModel* model, const SliceModel* slice)
{
    return model && slice && model->isConnected() && model->backendCanTransmit()
        && model->sliceOwnedByUs(slice->sliceId())
        && !modeIsReceiveOnly(model->backendCapabilities(), slice->mode())
        && model->panTransmitInhibitReason(slice->panId()).isEmpty();
}

QString TciProtocol::sanitizeSliceLetter(const QString& letter)
{
    QString clean;
    for (const QChar c : letter) {
        if (c.isLetterOrNumber())
            clean.append(c);
    }
    return clean.left(2);
}

// Reports only what TciServer has pushed. There is deliberately no scan
// fallback: -1 is not exclusively a startup state — TciServer also pushes it
// when the focused slice is removed, and in that window the optimistic-set
// overlap it was assumed to avoid IS possible (SliceModel::setActive() marks
// the incoming slice before the radio echoes active=0 on the outgoing one, so
// a scan can see two). Scanning there would answer a GET, or seed a newly
// connected client's init burst, with a slice that was never broadcast, so
// GET-polling and broadcast-listening clients would disagree about focus.
// Staying silent keeps every path consistent with the broadcast stream.
bool TciProtocol::resolveActiveSlice(int& trx, QString& letter) const
{
    if (m_activeTrx < 0)
        return false;
    trx = m_activeTrx;
    letter = m_activeLetter;
    return true;
}

long long TciProtocol::mhzToHz(double mhz)
{
    return static_cast<long long>(std::round(mhz * 1e6));
}

TciProtocol::TciProtocol(RadioModel* model, TciRoutingState* routingState,
                         const TciTrxMap* trxMap)
    : m_model(model)
    , m_routingState(routingState)
    , m_trxMap(trxMap)
{}

// ── Mode conversion ────────────────────────────────────────────────────────

QString TciProtocol::smartsdrToTci(const QString& mode)
{
    static const QMap<QString, QString> map = {
        {"USB",  "usb"},   {"LSB",  "lsb"},
        {"CW",   "cw"},    {"CWL",  "cwr"},
        {"AM",   "am"},    {"SAM",  "sam"},
        {"FM",   "fm"},    {"NFM",  "nfm"},
        {"DFM",  "fm"},    {"FDM",  "fm"},
        {"DIGU", "digu"},  {"DIGL", "digl"},
        {"RTTY", "rtty"},  {"FDV",  "digu"},
        {"FDVU", "digu"},  {"FDVL", "digl"},
    };
    return map.value(mode.toUpper(), "usb");
}

QString TciProtocol::tciToSmartSDR(const QString& mode, bool* ok)
{
    static const QMap<QString, QString> map = {
        {"usb",  "USB"},   {"lsb",  "LSB"},
        {"cw",   "CW"},    {"cwr",  "CWL"},
        {"am",   "AM"},    {"sam",  "SAM"},
        {"fm",   "FM"},    {"nfm",  "NFM"},
        {"digu", "DIGU"},  {"digl", "DIGL"},
        {"rtty", "RTTY"},
    };
    const auto it = map.find(mode.toLower());
    if (ok) *ok = (it != map.end());
    return it != map.end() ? it.value() : QStringLiteral("USB");
}

// ── Helpers ────────────────────────────────────────────────────────────────

// ANAN fork build 905 (operator, 29.11: "TCI macros put the radio on transmit
// but nothing is keyed -- check it is wired to our keyer; it must use the same
// mechanism as our own macro"). The CWX panel's F-keys send through the local
// TX controller: a captured CWX input, admitted by the TX coordinator, whose
// route dispatches each text segment under that input's own operation
// (RadioModel::requestProducerCwx). TCI went through CwxModel::send(text) with
// no route -- the model's default admission and the shared CWX operation
// member. Now TCI text takes the panel's path; the old one only when there is
// no local TX controller. Runs on the model's thread.
// Build 915: returns whether the text was admitted (the TCI CW controller
// stops its message when it was not).
static bool sendCwTextAsPanel(RadioModel* model, const QString& text, const char* what)
{
    if (const std::shared_ptr<TxController> controller = model->localTxController()) {
        const TxController::Input input = controller->capture(TxController::Activity::Cwx);
        if (input.belongsTo(model)) {
            const QString shown = text;
            const bool ok = input.send(text, [what, shown] {
                qCInfo(lcCat).noquote() << "TCI:" << what << "admitted, keying" << shown;
            });
            if (!ok)
                qCWarning(lcCat) << "TCI:" << what << "refused by the TX coordinator "
                                    "(the CWX panel's F-key would be refused too)";
            return ok;
        }
    }
    qCWarning(lcCat) << "TCI:" << what << "-- no local TX controller, the CWX model's own path";
    model->cwxModel().send(text);
    return true;
}

// Parse an int argument (#4867). QString::toInt() returns 0 on failure, which
// turns malformed input into a valid-looking command (#4345, #4523); a bad trx
// would land on slice 0. `out` is untouched on a missing/unparseable arg, and
// callers drop the command on false (the TCI "ignore silently" posture). Range
// clamps and lenient forms remain the caller's. Base 10 only: auto-base would
// make `mute:0x1,false` address slice 1 (tested).
// ANAN fork build 896: TCI CW text as Thetis takes it (TCIServer.cs,
// decodeTciText / parseMacroText): '^' ':', '~' ',', '*' ';' (the escapes of
// the protocol's own separators); |SK| |AR| |KN| |SN| |BT| |BK| |AS| -> the
// prosign characters; '>' / '<' -- 5 WPM faster / slower from there on.
// The speed steps become the program's keyer modifiers: each word after a
// step gets as many '+' / '-' as make up the change (speedStep WPM each).
// Build 915: levelWpm carries the '>' / '<' speed level in and out, so a
// message sent in parts (TCI CW controller: prefix, callsign, suffix) goes on
// at the speed the previous part ended with, as Thetis' parseMacroText does.
static QString tciCwTextToKeyerLevel(const QString& raw, int speedStep, int& levelWpm);

static QString tciCwTextToKeyer(const QString& raw, int speedStep)
{
    int level = 0;
    return tciCwTextToKeyerLevel(raw, speedStep, level);
}

static QString tciCwTextToKeyerLevel(const QString& raw, int speedStep, int& levelWpm)
{
    QString text = raw;
    text.replace(QLatin1Char('^'), QLatin1Char(':'));
    text.replace(QLatin1Char('~'), QLatin1Char(','));
    text.replace(QLatin1Char('*'), QLatin1Char(';'));
    const int step = std::max(1, speedStep);
    QString out;
    bool wordStart = true;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text[i];
        if (ch == QLatin1Char('|')) {
            const int end = text.indexOf(QLatin1Char('|'), i + 1);
            if (end > i + 1) {
                const QString tok = text.mid(i + 1, end - i - 1).trimmed().toUpper();
                QString pro = tok;
                if (tok == QLatin1String("SK")) pro = QStringLiteral("*");
                else if (tok == QLatin1String("AR")) pro = QStringLiteral("+");
                else if (tok == QLatin1String("KN")) pro = QStringLiteral("(");
                else if (tok == QLatin1String("SN")) pro = QStringLiteral("!");
                else if (tok == QLatin1String("BT")) pro = QStringLiteral("=");
                else if (tok == QLatin1String("BK")) pro = QStringLiteral("\\");
                else if (tok == QLatin1String("AS")) pro = QStringLiteral("%");
                if (wordStart && levelWpm != 0) {
                    const int n = std::max(1, (std::abs(levelWpm) + step / 2) / step);
                    out += QString(n, levelWpm > 0 ? QLatin1Char('+') : QLatin1Char('-'));
                }
                out += pro;
                wordStart = false;
                i = end;
                continue;
            }
        }
        if (ch == QLatin1Char('>') || ch == QLatin1Char('<')) {
            levelWpm += ch == QLatin1Char('>') ? 5 : -5;
            continue;
        }
        if (ch.isSpace()) {
            out += QLatin1Char(' ');
            wordStart = true;
            continue;
        }
        if (wordStart && levelWpm != 0) {
            const int n = std::max(1, (std::abs(levelWpm) + step / 2) / step);
            out += QString(n, levelWpm > 0 ? QLatin1Char('+') : QLatin1Char('-'));
        }
        out += ch;
        wordStart = false;
    }
    return out;
}

static bool argToInt(const QStringList& args, int idx, int& out)
{
    if (idx < 0 || idx >= args.size()) return false;
    bool ok = false;
    const int parsed = args[idx].toInt(&ok);
    if (!ok) return false;
    out = parsed;
    return true;
}

// TCI booleans are exactly "true"/"false" (case-insensitive); anything else
// returns false so the caller drops the command (#4867), rather than
// `mute:0,yes` unmuting. Not used by cmdTune/cmdKeyer: those must fail closed,
// so any non-"true" there means stop, keeping the bare comparison.
static bool argToBool(const QStringList& args, int idx, bool& out)
{
    if (idx < 0 || idx >= args.size()) return false;
    const QString v = args[idx].trimmed().toLower();
    // ANAN fork build 914: TCI 2.1 section 4.7 note 3 -- "true" or "1" (any
    // case) is true; "0" is taken as false too. Other words are still
    // dropped (#4867), not read as false.
    if (v == QLatin1String("true") || v == QLatin1String("1"))  { out = true;  return true; }
    if (v == QLatin1String("false") || v == QLatin1String("0")) { out = false; return true; }
    return false;
}

// Build 914: the fail-closed form for verbs that key the transmitter (tune,
// keyer): only "true" / "1" means ON, anything else means OFF.
static bool tciTrueWord(const QString& arg)
{
    const QString v = arg.trimmed().toLower();
    return v == QLatin1String("true") || v == QLatin1String("1");
}

static bool argToLongLong(const QStringList& args, int idx, long long& out)
{
    if (idx < 0 || idx >= args.size()) return false;
    bool ok = false;
    const long long parsed = args[idx].toLongLong(&ok);
    if (!ok) return false;
    out = parsed;
    return true;
}

// std::isfinite is part of the check, not extra paranoia: Qt's toDouble()
// parses the literals "inf"/"-inf"/"nan" and reports ok, so the ok flag alone
// lets them through to the arithmetic. That is how `volume:inf` muted the
// radio until #4848 — lround(+inf) is out of long's range and the narrowing
// cast landed on 0. Overflow ("1e400") already clears ok; the literal
// spellings do not, which is exactly why this belongs in the shared helper
// rather than in each caller that remembers.
static bool argToDouble(const QStringList& args, int idx, double& out)
{
    if (idx < 0 || idx >= args.size()) return false;
    bool ok = false;
    const double parsed = args[idx].toDouble(&ok);
    if (!ok || !std::isfinite(parsed)) return false;
    out = parsed;
    return true;
}

SliceModel* TciProtocol::sliceForTrx(int trx) const
{
    if (m_trxMap)
        return m_trxMap->sliceForTrx(m_model, trx);
    return resolveSliceForTrx(m_model, trx);
}

SliceModel* TciProtocol::resolveSliceForTrxStrict(RadioModel* model, int trx)
{
    if (!model || !model->isConnected()) return nullptr;
    const QList<SliceModel*> slices = model->slices();
    if (trx >= 0 && trx < slices.size())
        return slices.at(trx);

    // Compatibility fallback for clients that learned raw Flex slice ids from
    // older AetherSDR builds.
    for (auto* s : slices) {
        if (s && s->sliceId() == trx) return s;
    }
    return nullptr;
}

SliceModel* TciProtocol::resolveSliceForTrx(RadioModel* model, int trx)
{
    if (SliceModel* resolved = resolveSliceForTrxStrict(model, trx))
        return resolved;
    // Fallback: first slice. Read paths keep the guess (tci-receivers.md
    // rule 3); keying paths use the strict resolver instead (#4547).
    if (!model || !model->isConnected()) return nullptr;
    const QList<SliceModel*> slices = model->slices();
    return slices.isEmpty() ? nullptr : slices.first();
}

// ANAN fork build 914: whether a receiver's noise reduction is on, for TCI.
// On an ANAN it is the receiver applet's own (AnanRxDspStore, the main
// receiver's for a sub receiver), not the slice's radio-side NR flag.
// ANAN fork build 915: for the TCI CW controller (TciCwController).
QString TciProtocol::cwTextToKeyer(const QString& raw, int speedStep, int* levelWpm)
{
    int level = levelWpm ? *levelWpm : 0;
    const QString out = tciCwTextToKeyerLevel(raw, speedStep, level);
    if (levelWpm)
        *levelWpm = level;
    return out;
}

bool TciProtocol::sendCwKeyerText(RadioModel* model, const QString& keyerText, const char* what)
{
    if (!model || keyerText.trimmed().isEmpty())
        return false;
    if (!model->hasRadioSideCwKeyer()) {
        qCWarning(lcCat) << "TCI:" << what << "ignored -- radio has no radio-side CW keyer";
        return false;
    }
    const QString rejection = model->cwTextValidationError(keyerText);
    if (!rejection.isEmpty()) {
        qCWarning(lcCat) << "TCI:" << what << "ignored:" << rejection;
        return false;
    }
    qCInfo(lcCat).noquote() << "TCI:" << what << "->" << keyerText << "at"
                            << model->cwxModel().speed() << "WPM (macro speed)";
    return sendCwTextAsPanel(model, keyerText, what);
}

SliceModel* TciProtocol::ananSplitTxSlice(RadioModel* model, const SliceModel* rxSlice)
{
    if (!model || !rxSlice)
        return nullptr;
    const int id = rxSlice->sliceId();
    if (id < 0 || id >= 6)
        return nullptr;   // a sub receiver has no split of its own
    const auto usable = [model](int sid) -> SliceModel* {
        SliceModel* s = model->slice(sid);
        return s && model->sliceOwnedByUs(sid) ? s : nullptr;
    };
    SliceModel* sub = usable(id + 6);   // its SPLIT VFO (Hl2Backend kSplitUiBase)
    if (sub && sub->isTxSlice())
        return sub;
    if (id == 0) {
        if (SliceModel* rx2 = usable(1))
            return rx2;                 // VFO B of trx 0 (build 910)
        return sub;
    }
    if (sub)
        return sub;
    // Build 919 (operator, 30.11: "no split comes on, and slice B's TX is not
    // lit" after split_enable:1,true): Thetis' split is one switch for both
    // receivers (handleSplitEnableMessage: rx 0 or 1 -> VFOSplit), with VFO B
    // receiver 2's frequency -- so for receiver 2 without a sub receiver of
    // its own, split is the transmitter on receiver 2 itself.
    if (id == 1)
        return usable(1);
    return nullptr;
}

bool TciProtocol::ananSplitOn(RadioModel* model, const SliceModel* rxSlice, bool splitRequested)
{
    const SliceModel* b = ananSplitTxSlice(model, rxSlice);
    if (!b || !b->isTxSlice())
        return false;
    return b->sliceId() >= 6 || splitRequested;
}

bool TciProtocol::trxNrOn(RadioModel* model, const SliceModel* slice)
{
    if (!slice)
        return false;
    if (model && model->isAnanRadio() && !model->radioSideNoiseReductionAvailable())
        return anan_rxdsp::nrOn(anan_rxdsp::ownerOf(slice->sliceId()));
    return slice->nrOn();
}

SliceModel* TciProtocol::sliceForVfo(int trx, int channel) const
{
    SliceModel* rxSlice = sliceForTrx(trx);
    if (!rxSlice || channel == 0 || !m_model) {
        return rxSlice;
    }
    // ANAN fork build 910 (operator, 29.11: "vfo:0,0 answered with
    // vfo:1,1 too -- VFO A and B mixed up; do it as in Thetis"). Thetis
    // (TCIServer.cs handleVFOMessage): channel 1 of trx 0 is VFO B, which with
    // RX2 on is RX2's frequency; trx 1's channels 0 and 1 are RX2 / VFO B. The
    // channels belong to the VFOs, never to "whichever slice transmits" (the
    // FlexRadio split model below). Here: VFO B of trx 0 = the trx 1 receiver
    // (slice B; without it, trx 0's own); trx 1 and up -- their own receiver.
    if (m_model->isAnanRadio()) {
        if (trx == 0) {
            SliceModel* b = sliceForTrx(1);
            return b ? b : rxSlice;
        }
        return rxSlice;
    }

    if (m_routingState && m_routingState->txSliceId() >= 0) {
        if (SliceModel* routed = m_model->slice(m_routingState->txSliceId())) {
            return routed;
        }
    }
    if (SliceModel* txSlice = m_model->txSlice(); txSlice && txSlice != rxSlice) {
        return txSlice;
    }
    return rxSlice;
}

// TRX of the TX slice for the request/response path (init burst, DRIVE /
// TUNE_DRIVE replies); 0 when none is TX, because the wire needs an index.
// TciServer::txTrxIndex() differs on purpose: it serves async broadcasts fired
// during a band-change slice recreate, before the TX flag returns, so it falls
// back to a cached last TX trx (#4161).
int TciProtocol::txSliceTrxOrNone(RadioModel* model)
{
    if (!model) {
        return -1;
    }
    for (SliceModel* slice : model->slices()) {
        if (slice && slice->isTxSlice()) {
            return tciTrxForSlice(model, slice);
        }
    }
    return -1;
}

int TciProtocol::txTrx() const
{
    const int trx = m_trxMap ? m_trxMap->txSliceTrxOrNone(m_model)
                             : txSliceTrxOrNone(m_model);
    return trx < 0 ? 0 : trx;  // request/response wire needs a concrete index
}

// DDS = the IQ-stream center frequency a skimmer (CW Skimmer / SDC) decodes
// against. On FlexRadio the DAX IQ stream is a *panadapter* stream centered on
// the pan, not the slice (FlexLib: DAXIQChannel is a Panadapter property), so
// the center is the panadapter center, not the slice/VFO frequency. Reporting
// the slice freq mis-maps every detected signal by (slice − panCenter) Hz.
// Falls back to the slice frequency if the pan can't be resolved or has not
// received a normalized center update yet. (#3910, #3913 review)
long long TciProtocol::ddsCenterHz(RadioModel* model, const SliceModel* slice)
{
    if (!slice) {
        return 0;
    }
    // ANAN fork build 912 (operator, 29.11: "dds is not a centre, it is the
    // frequency the DDC in the transceiver is tuned to"): on an ANAN the
    // receiver's DDC (NCO) frequency -- what its I/Q (the TCI I/Q tap) is
    // made around, as Thetis' DDS -- not the panadapter view, which a zoomed
    // drag moves inside the DDC's band without retuning it.
    if (model && model->isAnanRadio()) {
        const long long ddc = model->ananDdcHzForSlice(slice->sliceId());
        if (ddc > 0)
            return ddc;
    }
    if (model) {
        PanadapterModel* pan = model->panadapter(slice->panId());
        if (pan && pan->centerKnown()) {
            return mhzToHz(pan->centerMhz());
        }
    }
    return mhzToHz(slice->frequency());
}

QString TciProtocol::thetisBandName(long long hz)
{
    struct B { long long lo, hi; const char* name; };
    static constexpr B kBands[] = {
        {1800000, 2000000, "b160m"}, {3500000, 4000000, "b80m"}, {5250000, 5450000, "b60m"},
        {7000000, 7300000, "b40m"}, {10100000, 10150000, "b30m"}, {14000000, 14350000, "b20m"},
        {18068000, 18168000, "b17m"}, {21000000, 21450000, "b15m"}, {24890000, 24990000, "b12m"},
        {28000000, 29700000, "b10m"}, {50000000, 54000000, "b6m"}, {144000000, 148000000, "b2m"},
    };
    for (const B& b : kBands) {
        if (hz >= b.lo && hz <= b.hi)
            return QString::fromLatin1(b.name);
    }
    return QStringLiteral("gen");
}

QString TciProtocol::txFrequencyLines(RadioModel* model, const TciTrxMap* trxMap)
{
    if (!model)
        return {};
    SliceModel* tx = model->txSlice();
    if (!tx)
        return {};
    const long long hz = mhzToHz(tx->frequency());
    const int txTrx = trxMap ? trxMap->trxForSlice(model, tx) : tciTrxForSlice(model, tx);
    SliceModel* rx2 = trxMap ? trxMap->sliceForTrxStrict(model, 1) : nullptr;
    const bool rx2On = rx2 != nullptr;   // a receiver on trx 1: Thetis' RX2 on
    return QStringLiteral("tx_frequency:%1;tx_frequency_ex:%1,%2,%3,%4;")
        .arg(hz)
        .arg(thetisBandName(hz))
        .arg(rx2On ? "true" : "false")
        .arg(txTrx == 1 ? "true" : "false");
}

// ANAN fork build 887: TCI's squelch level is in dB (-140 .. 0), the
// slice's 0-100; and TCI's name of the medium AGC is "normal".
static int tciSqlDbFromLevel(int level)
{
    return static_cast<int>(std::lround(-140.0 + 1.4 * std::clamp(level, 0, 100)));
}

static int tciSqlLevelFromDb(int db)
{
    return static_cast<int>(std::lround((std::clamp(db, -140, 0) + 140) / 1.4));
}

static QString tciAgcName(const QString& mode)
{
    const QString m = mode.toLower();
    return (m == QLatin1String("med") || m == QLatin1String("medium")) ? QStringLiteral("normal") : m;
}

// ── Init burst ─────────────────────────────────────────────────────────────

// ANAN fork build 508 (operator's log, 18.11: TciCwSkimmer 0.7.5 set to 192 kHz
// still sent "iq_samplerate:96000"). The only thing in the init burst that
// said 96 kHz was "if_limits:-48000,48000", hard-coded from the Flex DAX I/Q
// maximum -- the half-width of the I/Q band on offer, which a skimmer takes
// as the widest it may ask for. The ANAN tap serves up to 384 kHz (the
// receiver rate is raised to the request, TciServer::raiseReceiverRateForIq),
// so its limits are +-192 kHz. A GET answered +-10 kHz; it gives the same now.
static QString ifLimitsLine(RadioModel* model)
{
    const bool nativeIq = model && !model->backendCapabilities().hasDaxStreams
                          && model->backendDeclaresExtension(QStringLiteral("hl2"));
    // Build 899 (operator, 29.11: "if_limits:-192000,192000 and
    // iq_samplerate:384000 -- the program is at 96 kHz, and that is what
    // must go to the client"): half the receiver's rate as it is set now;
    // +-192 kHz only while the radio has not reported its rate yet.
    int half = 48000;
    if (nativeIq) {
        const int ddc = anan::AnanUiState::instance().sampleRateHz;
        half = ddc > 0 ? ddc / 2 : 192000;
    }
    return QStringLiteral("if_limits:%1,%2;").arg(-half).arg(half);
}

QString TciProtocol::generateInitBurst()
{
    QString burst;

    // Init commands (spec 4.1), in spec order. READY is sent last, after the full
    // state including stream parameters, as ExpertSDR3 does: SDC / CW Skimmer
    // latch settings on READY, so an early READY gives them defaults (notably a
    // wrong iq_samplerate). eesdr-tci imposes no pre-READY grammar.
    // ANAN fork build 887: in ExpertSDR's order (its own sessions, recorded
    // in Thetis' TCIServer.cs): protocol, device, receive_only, trx_count,
    // channels_count, vfo_limits, if_limits, modulations_list -- a client may
    // take the first line to tell whom it talks to. The lines themselves are
    // as before.
    burst += QStringLiteral("protocol:ExpertSDR3,2.0;");
    burst += QStringLiteral("device:AetherSDR;");
    burst += QStringLiteral("receive_only:false;");

    const auto slices = m_model ? m_model->slices() : QList<SliceModel*>{};
    // #4567: with stable bindings, a transient hole (band-change settle
    // window) must not advertise a count below an index a client is using —
    // the map reports 1 + the highest trx in use instead of the list size.
    int trxCount = m_trxMap ? m_trxMap->trxCount(m_model) : slices.size();
    if (trxCount < 1) trxCount = 1;
    burst += QStringLiteral("trx_count:%1;").arg(trxCount);
    // `channels_count` (plural).  The TCI Protocol PDF spec lists this
    // as `CHANNEL_COUNT` (singular), but the reference implementation
    // (ars-ka0s/eesdr-tci on PyPI, used as the basis for many TCI
    // clients including the RF2K-S amplifier firmware) only recognises
    // the plural form — a singular-form command raises ValueError on
    // the client and aborts handshake parsing.  Implementation wins
    // over the PDF.
    burst += QStringLiteral("channels_count:2;");
    burst += QStringLiteral("vfo_limits:1000,75000000;");
    burst += ifLimitsLine(m_model);   // build 508

    // Identity chosen so WSJT-X's TCITransceiver keeps full TX amplitude: it
    // halves samples (K2 = 0.499/0x7FFF vs K1 = 0.999/0x7FFF) only when device is
    // "SunSDR2DX"/"SunSDR2PRO" AND protocol doesn't start with "ExpertSDR3"; we fail
    // both. "ExpertSDR3,1.5" also selects WSJT-X's ESDR3 command formats. The
    // RF2K-S whitelist (SunSDR2DX + ExpertSDR2) is not matched; a configurable
    // identity is #2806.
    burst += QStringLiteral("modulations_list:usb,lsb,cw,cwr,am,sam,fm,nfm,digu,digl,rtty;");
    // Build 323 (operator, 12.11: TciCwSkimmer gets every I/Q frame -- build
    // 321/322 counters -- and still restarts the stream after 5 s; the same
    // skimmer works with Thetis). Thetis announces "protocol:<name>,2.0;"
    // ("ExpertSDR3,2.0" when emulating ESDR3, which WSJT-X also accepts: it
    // keys on the name). TCI 1.x left the stream header's `length` ambiguous
    // (samples vs floats); 2.0 counts floats, which is what we send. A client
    // told 1.5 may read length 4096 as 4096 I/Q pairs and reject every frame.
    // Our stream frames are the 2.0 layout (channels at word 7), so say 2.0.

    // ── Phase 2: Current state notifications ──────────────────────────
    // Identical in syntax to the events fired by a live tuning
    // operation; clients cache them whether they arrive before or after
    // READY (verified in WSJT-X TCITransceiver.cpp, which parses every
    // command on arrival and uses READY only to advance its own init
    // state machine).
    if (m_model) {
        for (auto* s : slices) {
            int trx = m_trxMap ? m_trxMap->trxForSlice(m_model, s)
                               : tciTrxForSlice(m_model, s);
            const long long hz = mhzToHz(s->frequency());
            burst += QStringLiteral("vfo:%1,0,%2;").arg(trx).arg(hz);
            SliceModel* txVfo = sliceForVfo(trx, 1);
            const long long txHz = mhzToHz(txVfo ? txVfo->frequency() : s->frequency());
            burst += QStringLiteral("vfo:%1,1,%2;").arg(trx).arg(txHz);
            // Build 911: as Thetis' start-up, the IF of each VFO -- its
            // offset from the DDS (panadapter centre) it is heard in.
            if (m_model->isAnanRadio()) {
                burst += QStringLiteral("if:%1,0,%2;").arg(trx).arg(hz - ddsCenterHz(m_model, s));
                const SliceModel* bSlice = txVfo ? txVfo : s;
                burst += QStringLiteral("if:%1,1,%2;")
                             .arg(trx).arg(txHz - ddsCenterHz(m_model, bSlice));
            }
            // dds: = IQ-stream center (panadapter center). Skimmers learn the
            // IQ center only from this; without it every spot is mis-mapped by
            // (slice − panCenter) Hz. (#3910)
            burst += QStringLiteral("dds:%1,%2;").arg(trx).arg(ddsCenterHz(m_model, s));
            burst += QStringLiteral("modulation:%1,%2;")
                         .arg(trx).arg(smartsdrToTci(s->mode()));
            burst += QStringLiteral("rx_enable:%1,true;").arg(trx);

            // Filter
            burst += QStringLiteral("rx_filter_band:%1,%2,%3;")
                         .arg(trx).arg(s->filterLow()).arg(s->filterHigh());

            // RIT/XIT
            burst += QStringLiteral("rit_enable:%1,%2;")
                         .arg(trx).arg(s->ritOn() ? "true" : "false");
            burst += QStringLiteral("xit_enable:%1,%2;")
                         .arg(trx).arg(s->xitOn() ? "true" : "false");
            burst += QStringLiteral("rit_offset:%1,%2;")
                         .arg(trx).arg(static_cast<int>(s->ritFreq()));
            burst += QStringLiteral("xit_offset:%1,%2;")
                         .arg(trx).arg(static_cast<int>(s->xitFreq()));

            // Split — explicitly false so single-VFO operation is signalled.
            // The RF2K-S TCI client uses `split_enable:0,false;` as the
            // signal that VFO 0 is the active VFO; without ever receiving
            // it, its `currentPosition` stays None and get_frequency()
            // returns None, causing the amp to fall back to UNIV and show
            // "No TCI available" regardless of how many `vfo:` events it
            // receives.  (Source: rf-kit-gui_v198/operational_interface/
            // tciSupport.py, SplitThreadSafeValue.get() + extract_current_vfo.)
            {
                bool split = m_routingState && m_routingState->splitRequested();
                if (m_model->isAnanRadio())   // build 918
                    split = ananSplitOn(m_model, s, split);
                burst += QStringLiteral("split_enable:%1,%2;")
                             .arg(trx)
                             .arg(split ? QStringLiteral("true") : QStringLiteral("false"));
            }

            // Lock
            burst += QStringLiteral("lock:%1,%2;")
                         .arg(trx).arg(s->isLocked() ? "true" : "false");

            // SQL
            burst += QStringLiteral("sql_enable:%1,%2;")
                         .arg(trx)
                         .arg(s->receiveSquelchOn() ? "true" : "false");
            burst += QStringLiteral("sql_level:%1,%2;")
                         .arg(trx).arg(tciSqlDbFromLevel(s->receiveSquelchLevel()));   // build 887: dB

            // AGC
            burst += QStringLiteral("agc_mode:%1,%2;")
                         .arg(trx).arg(tciAgcName(s->receiveAgcMode()));   // build 887

            // DSP
            burst += QStringLiteral("rx_nb_enable:%1,%2;")
                         .arg(trx).arg(s->nbOn() ? "true" : "false");
            burst += QStringLiteral("rx_nr_enable:%1,%2;")
                         .arg(trx).arg(trxNrOn(m_model, s) ? "true" : "false");
            burst += QStringLiteral("rx_anf_enable:%1,%2;")
                         .arg(trx).arg(s->anfOn() ? "true" : "false");
            burst += QStringLiteral("rx_apf_enable:%1,%2;")
                         .arg(trx).arg(s->apfOn() ? "true" : "false");

            // Mute. Seeded here for the same reason sql/DSP are: without it a
            // connecting client's mute mirror starts at a default guess, and
            // mute was the one flag in this family the burst never carried
            // (#4161). audioMute() is the effective value -- it follows the
            // external-receive source when one is replacing Flex RX audio,
            // which is also what audioMuteChanged carries.
            // Build 914: the receiver's mute is rx_mute (TCI 2.1); mute is
            // the main one, sent once after the receivers.
            burst += QStringLiteral("rx_mute:%1,%2;")
                         .arg(trx).arg(s->audioMute() ? "true" : "false");

            // TX
            burst += QStringLiteral("tx_enable:%1,%2;")
                         .arg(trx).arg(transmitPermitted(m_model, s) ? "true" : "false");
        }

        burst += QStringLiteral("mute:%1;").arg(anyTrxMuted(m_model) ? "true" : "false");   // build 914

        // Global TX state
        auto& tx = m_model->transmitModel();
        bool isTx = tx.isTransmitting();
        const int txTrxIndex = txTrx();
        // ESDR3 format requires TRX index prefix for drive commands.
        // Without it, WSJT-X/JTDX crash parsing args.at(1) on a 1-element list.
        burst += QStringLiteral("drive:%1,%2;").arg(txTrxIndex).arg(tx.rfPower());
        burst += QStringLiteral("tune_drive:%1,%2;").arg(txTrxIndex).arg(tx.tunePower());
        burst += QStringLiteral("mic_level:%1;").arg(tx.micLevel());
        // Build 909: as Thetis' start-up (TCIServer.cs): the macro speed,
        // the macro delay and the keyer speed.
        burst += QStringLiteral("cw_macros_speed:%1;").arg(m_model->cwxModel().speed());
        burst += cmdCwMacrosDelay({}, false);
        burst += QStringLiteral("cw_keyer_speed:%1;").arg(tx.cwSpeed());
        burst += QStringLiteral("trx:%1,%2;").arg(txTrxIndex).arg(isTx ? "true" : "false");
        burst += QStringLiteral("tune:%1,%2;").arg(txTrxIndex).arg(tx.isTuning() ? "true" : "false");
        if (m_model->isAnanRadio())
            burst += txFrequencyLines(m_model, m_trxMap);   // build 911, as Thetis

        // Master AF volume — whole-radio (no trx prefix), same saved value
        // cmdVolume's GET returns, reported in dB per the TCI spec
        // (-60..0; ExpertSDR3 wire scale). Without it the init burst seeds
        // drive/mic_level but not AF, so a client's local mirror starts at
        // a default guess and the first AF-gain step jumps to that guess
        // instead of the radio's real level (Ulanzi/Elgato/StreamController
        // gain steppers).
        burst += QStringLiteral("volume:%1;")
                     .arg(volumeDbFromPercent(activeOutputVolumePercent(m_model)));

        // Which slice holds GUI focus (#4160) — AetherSDR extension. Without
        // it a control surface learns focus only from the next change event,
        // so every dial it owns targets trx 0 until the operator happens to
        // switch slices. Emitted pre-READY with the rest of the state dump.
        int activeTrx = -1;
        QString activeLetter;
        if (resolveActiveSlice(activeTrx, activeLetter)) {
            burst += QStringLiteral("active_slice:%1,%2;")
                         .arg(activeTrx).arg(activeLetter);
        }
    }

    // ── Phase 3: Audio / IQ stream configuration ──────────────────────
    // Last of the settings: clients-of-audio concerns (WSJT-X, CW
    // Skimmer / SDC), irrelevant to control-only clients like
    // amplifiers — which simply cache or ignore them pre-READY.
    burst += QStringLiteral("audio_samplerate:48000;");
    burst += QStringLiteral("audio_stream_sample_type:float32;");
    burst += QStringLiteral("audio_stream_channels:2;");
    burst += QStringLiteral("audio_stream_samples:2048;");
    burst += QStringLiteral("tx_stream_audio_buffering:50;");
    burst += QStringLiteral("iq_samplerate:%1;").arg(m_iqSampleRate);

    // START belongs in the state dump before READY: WSJT-X gates its
    // frequency/PTT path on the "switched on" flag that only START sets, and checks
    // it at READY (#5007). Stream lifecycle commands (audio_start/iq_start) are
    // still never emitted here (#3913).
    burst += QStringLiteral("start;");

    // READY terminates the settings dump — it must follow EVERY setting
    // (in particular iq_samplerate and start), because SDC / CW Skimmer
    // reads its cached settings the moment READY arrives.  Matches real
    // ExpertSDR3 behavior and the spec's READY definition ("sent after
    // the initialization commands").  Reported by Yuri UT4LW.
    burst += QStringLiteral("ready;");

    return burst;
}

// ── Command dispatch ───────────────────────────────────────────────────────

QString TciProtocol::handleCommand(const QString& cmd)
{
    m_pendingNotification.clear();
    m_pendingMasterVolume = -1;
    m_pendingTxGain = -1;
    m_pendingFocus = false;   // build 915
    m_vfoRequest.reset();
    m_splitRequest.reset();
    m_trxRequest.reset();

    if (cmd.isEmpty()) return {};

    // Parse: COMMAND_NAME:arg1,arg2,...
    // or just: COMMAND_NAME
    int colonIdx = cmd.indexOf(':');
    QString name = (colonIdx >= 0) ? cmd.left(colonIdx).toLower().trimmed()
                                   : cmd.toLower().trimmed();
    QStringList args;
    if (colonIdx >= 0) {
        QString argStr = cmd.mid(colonIdx + 1).trimmed();
        args = argStr.split(',', Qt::KeepEmptyParts);
        for (auto& a : args) a = a.trimmed();
    }

    // Determine if this is a set or get. TCI convention is: 0-1 args = GET
    // (no args, or trx index only), 2+ args = SET (trx index + value(s)).
    // Computed once up front so all dispatched commands see the correct
    // value — the previous implementation only set this AFTER the first
    // dispatch block, leaving early-dispatched commands (rx_volume,
    // cw_keyer_speed, mon_volume, rx_mute, rx_balance, …) with isSet=false
    // forever and silently treating SETs as GETs. See issue #1764.
    bool isSet = (args.size() >= 2);

    // Commands with special handling
    if (name == "start")            return cmdStart();
    if (name == "stop")             return cmdStop();
    if (name == "tx_enable")        return cmdTxEnable(args);
    if (name == "cw_msg")           return cmdCwMsg(args);
    if (name == "cw_macros")        return cmdCwMacros(args);
    if (name == "cw_macros_stop")   return cmdCwMacrosStop();
    if (name == "spot")             return cmdSpot(args);
    if (name == "spot_delete")      return cmdSpotDelete(args);
    if (name == "spot_clear")       return cmdSpotClear();
    // iq_start / iq_stop / iq_samplerate are handled entirely in
    // TciServer::onTextMessage, which owns the shared DAX IQ stream lifecycle
    // (per-receiver subscription sets, pan↔channel binding, refcounting across
    // clients). The single-stream implementations that used to live here were
    // removed rather than left unreachable: two implementations of one
    // lifecycle, one of them wrong, is how the wrong one comes back.
    if (name == "keyer")            return cmdKeyer(args);
    if (name == "cw_keyer_speed")   return cmdCwKeyerSpeed(args, isSet);
    if (name == "cw_macros_delay")  return cmdCwMacrosDelay(args, isSet);
    if (name == "cw_terminal")      return cmdCwTerminal(args, isSet);
    if (name == "dds")              return cmdDds(args, isSet);
    if (name == "if")               return cmdIf(args, isSet);
    if (name == "rx_channel_enable") return cmdRxChannelEnable(args, isSet);
    if (name == "rx_volume")        return cmdRxVolume(args, isSet);
    if (name == "rx_mute")          return cmdRxMute(args, isSet);
    if (name == "rx_balance")       return cmdRxBalance(args, isSet);
    if (name == "mon_enable")       return cmdMonEnable(args, isSet);
    if (name == "mon_volume")       return cmdMonVolume(args, isSet);
    if (name == "rx_nb_param")      return cmdRxNbParam(args, isSet);
    if (name == "rx_bin_enable")    return cmdRxBinEnable(args, isSet);
    if (name == "rx_anc_enable")    return cmdRxAncEnable(args, isSet);
    if (name == "rx_dse_enable")    return cmdRxDseEnable(args, isSet);
    if (name == "rx_nf_enable")     return cmdRxNfEnable(args, isSet);
    if (name == "digl_offset")      return cmdDiglOffset(args, isSet);
    if (name == "digu_offset")      return cmdDiguOffset(args, isSet);
    if (name == "set_in_focus")     return cmdSetInFocus();
    if (name == "tx_frequency")     return cmdTxFrequency();
    if (name == "vfo_limits")       return QStringLiteral("vfo_limits:1000,75000000;");   // build 887: as the init burst
    if (name == "if_limits")        return ifLimitsLine(m_model);   // build 508
    // ANAN fork build 914: TCI 2.1 -- VFO_LOCK is a server notification
    // ("a client can neither set nor read it"). It was an alias of lock:, so
    // Thetis' vfo_lock:rx,channel,state read the channel as the state.
    if (name == "vfo_lock")         return cmdVfoLock(args);
    if (name == "rx_enable")        return cmdRxEnable(args);

    // Bidirectional commands — isSet was already computed at the top of
    // this function, so the dispatch is uniform from here on.

    if (name == "vfo")              return cmdVfo(args, args.size() >= 3);
    if (name == "modulation")       return cmdModulation(args, isSet);
    if (name == "trx")              return cmdTrx(args, isSet);
    if (name == "tune")             return cmdTune(args, isSet);
    if (name == "drive")            return cmdDrive(args, isSet);
    if (name == "tune_drive")       return cmdTuneDrive(args, isSet);
    if (name == "mic_level")        return cmdMicLevel(args, isSet);
    if (name == "rit_enable")       return cmdRitEnable(args, isSet);
    if (name == "xit_enable")       return cmdXitEnable(args, isSet);
    if (name == "rit_offset")       return cmdRitOffset(args, isSet);
    if (name == "xit_offset")       return cmdXitOffset(args, isSet);
    if (name == "split_enable")     return cmdSplitEnable(args, isSet);
    if (name == "rx_filter_band")   return cmdRxFilterBand(args, isSet);
    if (name == "cw_macros_speed")  return cmdCwMacrosSpeed(args, isSet);
    // Build 896: Thetis' speed steps (cw_macros_speed_up:5 / _down:5).
    if (name == "cw_macros_speed_up" || name == "cw_macros_speed_down") {
        int step = 0;
        if (!m_model || args.size() != 1 || !argToInt(args, 0, step) || step <= 0)
            return {};
        // Build 909: the CWX (macro) speed, as Thetis IncreaseMacroSpeed.
        const int now = m_model->cwxModel().speed();
        const int wpm = std::clamp(now + (name == "cw_macros_speed_up" ? step : -step),
                                   m_model->cwTextMinWpm(), m_model->cwTextMaxWpm());
        qCInfo(lcCat) << "TCI:" << name << step << "->" << wpm << "WPM";
        QMetaObject::invokeMethod(m_model, [model = m_model, wpm]() {
            model->cwxModel().setSpeed(wpm);
        }, Qt::QueuedConnection);
        return {};
    }
    if (name == "lock")             return cmdLock(args, isSet);
    if (name == "sql_enable")       return cmdSqlEnable(args, isSet);
    if (name == "sql_level")        return cmdSqlLevel(args, isSet);
    if (name == "volume")           return cmdVolume(args, isSet);
    if (name == "mute")             return cmdMute(args, isSet);
    if (name == "agc_mode")         return cmdAgcMode(args, isSet);
    if (name == "agc_gain")         return cmdAgcGain(args, isSet);
    if (name == "rx_nb_enable")     return cmdRxNbEnable(args, isSet);
    if (name == "rx_nr_enable")     return cmdRxNrEnable(args, isSet);
    if (name == "rx_anf_enable")    return cmdRxAnfEnable(args, isSet);
    if (name == "rx_apf_enable")    return cmdRxApfEnable(args, isSet);

    // AetherSDR extensions (not in TCI v2.0 spec)
    if (name == "rx_record")        return cmdRxRecord(args, isSet);
    if (name == "rx_play")          return cmdRxPlay(args, isSet);
    if (name == "tx_gain")          return cmdTxGain(args, isSet);
    if (name == "active_slice")     return cmdActiveSlice(args);

    // Unknown command — ignore silently per TCI spec
    return {};
}

QString TciProtocol::pendingNotification()
{
    QString n = m_pendingNotification;
    m_pendingNotification.clear();
    return n;
}

std::optional<TciProtocol::VfoRequest> TciProtocol::takeVfoRequest()
{
    std::optional<VfoRequest> request = std::move(m_vfoRequest);
    m_vfoRequest.reset();
    return request;
}

std::optional<TciProtocol::SplitRequest> TciProtocol::takeSplitRequest()
{
    std::optional<SplitRequest> request = std::move(m_splitRequest);
    m_splitRequest.reset();
    return request;
}

std::optional<TciProtocol::TrxRequest> TciProtocol::takeTrxRequest()
{
    std::optional<TrxRequest> request = std::move(m_trxRequest);
    m_trxRequest.reset();
    return request;
}

std::optional<TciProtocol::TuneRequest> TciProtocol::takeTuneRequest()
{
    std::optional<TuneRequest> request = std::move(m_tuneRequest);
    m_tuneRequest.reset();
    return request;
}

// ── Command implementations ────────────────────────────────────────────────

QString TciProtocol::cmdStart()
{
    m_started = true;
    return QStringLiteral("start;");
}

QString TciProtocol::cmdStop()
{
    m_started = false;
    return QStringLiteral("stop;");
}

// ── VFO: get/set frequency ─────────────────────────────────────────────────

QString TciProtocol::cmdVfo(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx) || trx < 0)
        return {};

    int channel = 0;
    if (args.size() >= 2 && !argToInt(args, 1, channel))
        return {};
    if (channel < 0 || channel > 1)
        return {};
    auto* s = sliceForVfo(trx, channel);

    if (!isSet) {
        if (!s) return {};
        // Get: vfo:trx,channel,freq_hz;
        long long hz = static_cast<long long>(std::round(s->frequency() * 1e6));
        return QStringLiteral("vfo:%1,%2,%3;").arg(trx).arg(channel).arg(hz);
    }

    // Set: vfo:trx,channel,freq_hz
    if (args.size() < 3) return {};
    long long hz = 0;
    if (!argToLongLong(args, 2, hz) || hz < 0) return {};
    m_vfoRequest = VfoRequest { trx, channel, hz };
    return {};
}

// ── Modulation: get/set mode ───────────────────────────────────────────────

QString TciProtocol::cmdModulation(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("modulation:%1,%2;")
                   .arg(trx).arg(smartsdrToTci(s->mode()));
    }

    if (args.size() < 2) return {};
    bool modOk = false;
    QString sdrMode = tciToSmartSDR(args[1], &modOk);
    if (!modOk) {
        // Unrecognised modulation name. The server already advertises the
        // accepted set in modulations_list at connect time, so anything
        // outside it is a client error, not something to guess a mode for.
        // Previously this silently fell through to USB and echoed the
        // client's own (wrong) name in one notification while a second
        // notification carried the real "usb" the slice actually became —
        // two conflicting lines a client can't reconcile (#4523). Dropped
        // instead, matching the "ignore silently" posture the parser
        // already takes for unrecognised commands.
        return {};
    }
    QMetaObject::invokeMethod(s, [s, sdrMode]() {
        s->setMode(sdrMode);
    }, Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("modulation:%1,%2;")
                                .arg(trx).arg(args[1].toLower());
    return {};
}

// ── TRX: get/set TX state ──────────────────────────────────────────────────

QString TciProtocol::cmdTrx(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx) || trx < 0)
        return {};

    if (!isSet) {
        const bool tx = m_model && m_model->isRadioTransmitting();
        return QStringLiteral("trx:%1,%2;").arg(trx).arg(tx ? "true" : "false");
    }

    m_trxRequest = parseTrxRequest(args);
    return {};
}

std::optional<TciProtocol::TrxRequest> TciProtocol::parseTrxRequest(const QStringList& args)
{
    int trx = 0;
    if (args.size() < 2 || !argToInt(args, 0, trx) || trx < 0) { return {}; }
    bool on = false;
    if (!argToBool(args, 1, on)) { return {}; }   // build 914: "1" / "0" too
    const QString source = args.size() >= 3 ? args[2].trimmed().toLower() : QString();
    return TrxRequest{trx, on, source};
}

// ── TX_ENABLE: output-only TX assignment state ─────────────────────────────

QString TciProtocol::cmdTxEnable(const QStringList& args)
{
    // ANAN fork build 914: TCI 2.1 -- "Read TX_ENABLE:arg1; Reply
    // TX_ENABLE:arg1,arg2; ... only ExpertSDR3 controls this parameter -- a
    // set request from a client is ignored, the server replies with the
    // current state." Both forms were dropped without a reply.
    int trx = 0;
    if (args.isEmpty() || !argToInt(args, 0, trx) || trx < 0)
        return {};
    SliceModel* s = m_trxMap ? m_trxMap->sliceForTrxStrict(m_model, trx)
                             : resolveSliceForTrxStrict(m_model, trx);
    if (!s)
        return {};   // note 5: a receiver out of range is ignored
    return QStringLiteral("tx_enable:%1,%2;")
        .arg(trx).arg(transmitPermitted(m_model, s) ? "true" : "false");
}

// ANAN fork build 914: RX_ENABLE (TCI 2.1, new) -- rx_enable:trx; is read,
// rx_enable:trx,state; a set. The init burst announced rx_enable:trx,true for
// every receiver, but the command itself was unknown. A receiver is enabled
// while it exists; it is opened and closed in the program, so a set is
// answered with the state in force (the first transceiver is always on).
QString TciProtocol::cmdRxEnable(const QStringList& args)
{
    int trx = 0;
    if (args.isEmpty() || !argToInt(args, 0, trx) || trx < 0)
        return {};
    const SliceModel* s = m_trxMap ? m_trxMap->sliceForTrxStrict(m_model, trx)
                                   : resolveSliceForTrxStrict(m_model, trx);
    if (args.size() >= 2) {
        bool wanted = false;
        if (!argToBool(args, 1, wanted))
            return {};
    }
    return QStringLiteral("rx_enable:%1,%2;").arg(trx).arg(s || trx == 0 ? "true" : "false");
}

// ── TUNE: get/set tune state ───────────────────────────────────────────────

QString TciProtocol::cmdTune(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};

    if (!isSet) {
        bool tuning = m_model && m_model->transmitModel().isTuning();
        return QStringLiteral("tune:%1,%2;").arg(trx).arg(tuning ? "true" : "false");
    }

    if (args.size() < 2) return {};
    // Deliberately NOT argToBool, and deliberately not the drop posture the
    // rest of this file uses: this verb keys the transmitter. Dropping an
    // unparseable `tune:0,<junk>` would leave a tuning carrier on the air,
    // so "anything that is not the word true" has to keep meaning STOP.
    // Fail closed, not silent — Constitution VI. (#4867 review)
    const bool tune = tciTrueWord(args[1]);   // build 914: "1" too
    if (trx < 0 && tune) {
        // A malformed start keys nothing; it is answered with the real state.
        const bool tuning = m_model && m_model->transmitModel().isTuning();
        return QStringLiteral("tune:%1,%2;").arg(txTrx()).arg(tuning ? "true" : "false");
    }
    if (trx < 0) {
        trx = txTrx();
    }
    // TciServer applies it, so the requester is answered with the state the
    // model reached — a refused start included.
    m_tuneRequest = TuneRequest{trx, tune};
    return {};
}

// ── DRIVE: get/set RF power ────────────────────────────────────────────────

// TCI v2.0 defines DRIVE and TUNE_DRIVE as per-transceiver commands:
// one argument reads that TRX; two arguments set TRX,power. Every outbound
// message must retain both fields because ESDR3-mode WSJT-X/JTDX read arg[1]
// after matching arg[0], and a one-field `drive:0;` can crash receiver 0.
// A no-argument read remains as an AetherSDR compatibility extension and
// reports the current TX TRX.
QString TciProtocol::cmdDrive(const QStringList& args, bool /*isSet*/)
{
    int trx = txTrx();
    if (args.size() <= 1) {
        if (!args.isEmpty()) {
            if (!argToInt(args, 0, trx) || trx < 0) return {};
        }
        const int pwr = m_model ? m_model->transmitModel().rfPower() : 0;
        return QStringLiteral("drive:%1,%2;").arg(trx).arg(pwr);
    }
    if (args.size() != 2) return {};

    int pwr = 0;
    if (!argToInt(args, 0, trx) || trx < 0
        || !argToInt(args, 1, pwr) || pwr < 0 || pwr > 100) return {};
    if (m_model) {
        QMetaObject::invokeMethod(m_model, [model = m_model, pwr]() {
            model->transmitModel().setRfPower(pwr);
        }, Qt::QueuedConnection);
    }

    m_pendingNotification = QStringLiteral("drive:%1,%2;").arg(trx).arg(pwr);
    return {};
}

// ── TUNE_DRIVE: get/set tune power ─────────────────────────────────────────

QString TciProtocol::cmdTuneDrive(const QStringList& args, bool /*isSet*/)
{
    int trx = txTrx();
    if (args.size() <= 1) {
        if (!args.isEmpty()) {
            if (!argToInt(args, 0, trx) || trx < 0) return {};
        }
        const int pwr = m_model ? m_model->transmitModel().tunePower() : 0;
        return QStringLiteral("tune_drive:%1,%2;").arg(trx).arg(pwr);
    }
    if (args.size() != 2) return {};

    int pwr = 0;
    if (!argToInt(args, 0, trx) || trx < 0
        || !argToInt(args, 1, pwr) || pwr < 0 || pwr > 100) return {};
    if (m_model) {
        QMetaObject::invokeMethod(m_model, [model = m_model, pwr]() {
            model->transmitModel().setTunePower(pwr);
        }, Qt::QueuedConnection);
    }

    m_pendingNotification = QStringLiteral("tune_drive:%1,%2;").arg(trx).arg(pwr);
    return {};
}

// ── MIC_LEVEL: get/set mic input gain ─────────────────────────────────────

// mic_level: global 0-100 % via TransmitModel::setMicLevel() (mic is
// whole-radio). Also accepts `mic_level:0,N;`, ignoring the trx.
QString TciProtocol::cmdMicLevel(const QStringList& args, bool /*isSet*/)
{
    if (args.isEmpty()) {
        int lvl = m_model ? m_model->transmitModel().micLevel() : 0;
        return QStringLiteral("mic_level:%1;").arg(lvl);
    }
    if (!m_model) return {};
    int lvl = 0;
    if (!argToInt(args, args.size() == 1 ? 0 : 1, lvl)) return {};
    QMetaObject::invokeMethod(m_model, [model = m_model, lvl]() {
        model->transmitModel().setMicLevel(lvl);
    }, Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("mic_level:%1;").arg(lvl);
    return {};
}

// ── TX_GAIN: get/set TCI TX audio gain (AetherSDR extension) ────────────────

// tx_gain is an AetherSDR extension — not in the TCI v2.0 spec. It controls
// TciServer's outbound TX gain (m_txGain), applied to WSJT-X/JTDX audio before
// the radio. Global command, 0-100 (percent of unity), matching the
// drive/tune_drive convention. Like cmdVolume, TciProtocol cannot reach
// TciServer directly, so a SET stashes the value in m_pendingTxGain and
// TciServer applies it via setTxGain() after handleCommand() returns.
QString TciProtocol::cmdTxGain(const QStringList& args, bool /*isSet*/)
{
    if (args.isEmpty()) {
        // GET — current TCI TX gain (0-100). TciServer persists the 0.0-1.0
        // value to TciTxGain whenever it changes.
        float g = AppSettings::instance().value("TciTxGain", "1.00").toFloat();
        return QStringLiteral("tx_gain:%1;").arg(qBound(0, qRound(g * 100.0f), 100));
    }
    // Same malformed-input shape as cmdVolume above, and the third instance
    // of it in this file after #4345's DRIVE read: "tx_gain:" splits to a
    // single empty string rather than an empty arg list, so it reaches the
    // SET branch, and an unchecked toInt() turns that into 0 — silently
    // muting the WSJT-X/JTDX TX audio path and broadcasting a well-formed
    // "tx_gain:0;" that a second client cannot tell from a real change.
    // Listed as item 2 of #4523's triage plan alongside cmdVolume; dropped
    // rather than guessed, matching the "ignore silently" posture the parser
    // already takes for unrecognised commands.
    int raw = 0;
    if (!argToInt(args, args.size() == 1 ? 0 : 1, raw)) {
        return {};
    }
    const int pct = qBound(0, raw, 100);
    m_pendingTxGain = pct;
    m_pendingNotification = QStringLiteral("tx_gain:%1;").arg(pct);
    return {};
}

// ── RIT ────────────────────────────────────────────────────────────────────

QString TciProtocol::cmdRitEnable(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("rit_enable:%1,%2;")
                   .arg(trx).arg(s->ritOn() ? "true" : "false");
    }

    if (args.size() < 2) return {};
    bool on = false;
    if (!argToBool(args, 1, on)) return {};
    int hz = s->ritFreq();
    QMetaObject::invokeMethod(s, [s, on, hz]() { s->setRit(on, hz); },
                              Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("rit_enable:%1,%2;")
                                .arg(trx).arg(on ? "true" : "false");
    return {};
}

QString TciProtocol::cmdRitOffset(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("rit_offset:%1,%2;")
                   .arg(trx).arg(static_cast<int>(s->ritFreq()));
    }

    if (args.size() < 2) return {};
    int offset = 0;
    if (!argToInt(args, 1, offset)) return {};
    bool on = s->ritOn();
    QMetaObject::invokeMethod(s, [s, on, offset]() {
        s->setRit(on, offset);
    }, Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("rit_offset:%1,%2;")
                                .arg(trx).arg(offset);
    return {};
}

// ── XIT ────────────────────────────────────────────────────────────────────

QString TciProtocol::cmdXitEnable(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("xit_enable:%1,%2;")
                   .arg(trx).arg(s->xitOn() ? "true" : "false");
    }

    if (args.size() < 2) return {};
    bool on = false;
    if (!argToBool(args, 1, on)) return {};
    int hz = s->xitFreq();
    QMetaObject::invokeMethod(s, [s, on, hz]() { s->setXit(on, hz); },
                              Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("xit_enable:%1,%2;")
                                .arg(trx).arg(on ? "true" : "false");
    return {};
}

QString TciProtocol::cmdXitOffset(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("xit_offset:%1,%2;")
                   .arg(trx).arg(static_cast<int>(s->xitFreq()));
    }

    if (args.size() < 2) return {};
    int offset = 0;
    if (!argToInt(args, 1, offset)) return {};
    bool on = s->xitOn();
    QMetaObject::invokeMethod(s, [s, on, offset]() {
        s->setXit(on, offset);
    }, Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("xit_offset:%1,%2;")
                                .arg(trx).arg(offset);
    return {};
}

// ── SPLIT ──────────────────────────────────────────────────────────────────

QString TciProtocol::cmdSplitEnable(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx) || trx < 0)
        return {};
    auto* s = sliceForTrx(trx);
    if (!isSet) {
        bool split = m_routingState && m_routingState->splitRequested();
        if (m_model && m_model->isAnanRadio()) {   // build 918: the TX on its split VFO
            return QStringLiteral("split_enable:%1,%2;").arg(trx)
                .arg(ananSplitOn(m_model, s, split) ? "true" : "false");
        }

        if (!m_routingState && s && m_model) {
            for (auto* sl : m_model->slices()) {
                if (sl->isTxSlice() && sl != s) {
                    split = true;
                    break;
                }
            }
        }
        return QStringLiteral("split_enable:%1,%2;").arg(trx).arg(split ? "true" : "false");
    }

    if (args.size() < 2)
        return {};
    bool on = false;
    if (!argToBool(args, 1, on)) {   // build 914: "1" / "0" too
        return {};
    }
    m_splitRequest = SplitRequest { trx, on };
    return {};
}

// ── RX Filter ──────────────────────────────────────────────────────────────

QString TciProtocol::cmdRxFilterBand(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("rx_filter_band:%1,%2,%3;")
                   .arg(trx).arg(s->filterLow()).arg(s->filterHigh());
    }

    if (args.size() < 3) return {};
    int lo = 0;
    int hi = 0;
    if (!argToInt(args, 1, lo) || !argToInt(args, 2, hi)) return {};
    QMetaObject::invokeMethod(s, [s, lo, hi]() {
        s->setFilterWidth(lo, hi);
    }, Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("rx_filter_band:%1,%2,%3;")
                                .arg(trx).arg(lo).arg(hi);
    return {};
}

// ── CW ─────────────────────────────────────────────────────────────────────

// Global commands (no trx) derive GET/SET from the argument count and read
// the value from the last argument, rather than trusting handleCommand()'s
// `isSet = args.size() >= 2` (per-slice shape): spec `cw_macros_speed:25;` is
// a SET, and `cw_macros_speed:0,25;` sets 25, not 0. Same as cmdVolume,
// cmdMicLevel and cmdTxGain.
// ANAN fork build 909 (operator, 29.11: "as in Thetis"): Thetis
// (TCIServer.cs CW controller) -- cw_macros_speed is the CWX form's WPM
// (CWXForm.WPM), kept with the form, the radio keyer untouched;
// cw_keyer_speed is the console's CW speed (CATCWSpeed, the radio keyer).
// Here the same: the macros' speed is the CWX model's (the CWX panel's WPM,
// saved as AnanCwxSpeed), the keyer's the CW applet's. Every change, from a
// client or from the program, goes to all clients (TciServer, build 909).
QString TciProtocol::cmdCwMacrosSpeed(const QStringList& args, bool /*isSet*/)
{
    if (args.isEmpty()) {
        int wpm = m_model ? m_model->cwxModel().speed() : 25;
        return QStringLiteral("cw_macros_speed:%1;").arg(wpm);
    }

    if (!m_model) return {};
    qCInfo(lcCat).noquote() << "TCI: cw_macros_speed" << args.join(QLatin1Char(','));   // build 896
    int wpm = 0;
    if (!argToInt(args, args.size() == 1 ? 0 : 1, wpm)) return {};
    if (wpm < m_model->cwTextMinWpm() || wpm > m_model->cwTextMaxWpm()) {
        return {};
    }
    QMetaObject::invokeMethod(m_model, [model = m_model, wpm]() {
        model->cwxModel().setSpeed(wpm);
    }, Qt::QueuedConnection);
    return {};   // build 909: the change is broadcast to every client
}

QString TciProtocol::cmdCwMsg(const QStringList& args)
{
    if (args.isEmpty() || !m_model) return {};
    // ANAN fork build 896: the TCI form (Thetis TCIServer.cs handleCwMsg):
    // cw_msg:trx,prefix,callsign,suffix -- the three parts sent in a row, "_"
    // an empty part, "CALL$3" the callsign three times; cw_msg:callsign alone
    // corrects the callsign of a message being sent (not done here: the text
    // is already queued). It keyed "0,PREFIX,CALL,SUFFIX" as one text before.
    qCInfo(lcCat).noquote() << "TCI: cw_msg" << args.join(QLatin1Char(','));
    if (args.size() < 4) {
        qCInfo(lcCat) << "TCI: cw_msg callsign update ignored (no live message edit)";
        return {};
    }
    auto field = [](QString f) {
        f = f.trimmed() == QLatin1String("_") ? QString() : f;
        return f;
    };
    const QString prefix = field(args[1]);
    QString callsign = field(args[2]).trimmed();
    const QString suffix = field(args.mid(3).join(QLatin1Char(',')));
    int repeat = 1;
    const int dollar = callsign.lastIndexOf(QLatin1Char('$'));
    if (dollar > 0 && dollar < callsign.size() - 1) {
        bool ok = false;
        const int n = callsign.mid(dollar + 1).toInt(&ok);
        if (ok) {
            repeat = std::clamp(n, 1, 9);
            callsign = callsign.left(dollar).trimmed();
        }
    }
    QStringList calls;
    for (int i = 0; i < repeat; ++i)
        calls << callsign;
    // ANAN fork build 914: TCI 2.1 section 3.2.2 -- "the parts are joined
    // with a single space, so the client does not have to add spaces itself;
    // a space already put by the client at a joint is not doubled".
    // cw_msg:0,TU,RA6LH,599 004 keyed "TURA6LH599 004" before.
    QString rawText;
    for (const QString& part : {prefix, calls.join(QLatin1Char(' ')), suffix}) {
        if (part.trimmed().isEmpty())
            continue;
        if (!rawText.isEmpty() && !rawText.endsWith(QLatin1Char(' '))
            && !part.startsWith(QLatin1Char(' ')))
            rawText += QLatin1Char(' ');
        rawText += part;
    }
    if (rawText.trimmed().isEmpty()) return {};
    QMetaObject::invokeMethod(m_model, [model = m_model, rawText]() {
        const QString text = tciCwTextToKeyer(rawText, model->cwxModel().speedStep());
        // Capability check runs HERE, on the model's thread, not in the caller:
        // this method is driven by the TCI client socket and RadioModel state is
        // not ours to read from it.
        if (!model->hasRadioSideCwKeyer()) {
            qCWarning(lcCat) << "TCI: cw_msg ignored \u2014 radio has no radio-side "
                                "CW keyer";
            return;
        }
        const QString rejection = model->cwTextValidationError(text);
        if (!rejection.isEmpty()) {
            qCWarning(lcCat) << "TCI: cw_msg ignored:" << rejection;
            return;
        }
        qCInfo(lcCat).noquote() << "TCI: cw_msg ->" << text;
        sendCwTextAsPanel(model, text, "cw_msg");
    }, Qt::QueuedConnection);
    return {};
}

// ── Lock ───────────────────────────────────────────────────────────────────

// ANAN fork build 915: Thetis' form (handleVFOLock) -- vfo_lock:trx,ch;
// reads, vfo_lock:trx,ch,state; sets the lock of that VFO (channel B of trx
// 0 on an ANAN: the trx 1 receiver, build 910). In the TCI 2.1 text it is a
// server notification only; the reply has the same three fields.
QString TciProtocol::cmdVfoLock(const QStringList& args)
{
    if (args.size() < 2 || args.size() > 3) return {};
    int trx = 0;
    int ch = 0;
    if (!argToInt(args, 0, trx) || !argToInt(args, 1, ch) || trx < 0 || ch < 0 || ch > 1)
        return {};
    SliceModel* s = sliceForVfo(trx, ch);
    if (!s) return {};
    if (args.size() == 2)
        return QStringLiteral("vfo_lock:%1,%2,%3;").arg(trx).arg(ch).arg(s->isLocked() ? "true" : "false");
    bool on = false;
    if (!argToBool(args, 2, on)) return {};
    QMetaObject::invokeMethod(s, [s, on]() { s->setLocked(on); }, Qt::QueuedConnection);
    m_pendingNotification = QStringLiteral("vfo_lock:%1,%2,%3;").arg(trx).arg(ch).arg(on ? "true" : "false");
    return QStringLiteral("vfo_lock:%1,%2,%3;").arg(trx).arg(ch).arg(on ? "true" : "false");
}

QString TciProtocol::cmdLock(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("lock:%1,%2;")
                   .arg(trx).arg(s->isLocked() ? "true" : "false");
    }

    if (args.size() < 2) return {};
    bool on = false;
    if (!argToBool(args, 1, on)) return {};
    QMetaObject::invokeMethod(s, [s, on]() { s->setLocked(on); },
                              Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("lock:%1,%2;")
                                .arg(trx).arg(on ? "true" : "false");
    return {};
}

// ── Squelch ────────────────────────────────────────────────────────────────

QString TciProtocol::cmdSqlEnable(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("sql_enable:%1,%2;")
                   .arg(trx)
                   .arg(s->receiveSquelchOn() ? "true" : "false");
    }

    if (args.size() < 2) return {};
    bool on = false;
    if (!argToBool(args, 1, on)) return {};
    auto& pending = (*m_pendingSquelch)[trx];
    pending.on = on;
    queueSquelch(s, trx, on, pending.level.value_or(s->receiveSquelchLevel()));

    m_pendingNotification = QStringLiteral("sql_enable:%1,%2;")
                                .arg(trx).arg(on ? "true" : "false");
    return {};
}

QString TciProtocol::cmdSqlLevel(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    // ANAN fork build 887: TCI / ExpertSDR / Thetis sql_level is in dB
    // (-140 .. 0; ExpertSDR's default -80), the slice's squelch 0-100:
    // linear between them. A positive value is the old 0-100 form.
    if (!isSet) {
        return QStringLiteral("sql_level:%1,%2;")
                   .arg(trx).arg(tciSqlDbFromLevel(s->receiveSquelchLevel()));
    }

    if (args.size() < 2) return {};
    int level = 0;
    if (!argToInt(args, 1, level)) return {};
    if (level < 0) level = tciSqlLevelFromDb(level);
    auto& pending = (*m_pendingSquelch)[trx];
    pending.level = level;
    queueSquelch(s, trx, pending.on.value_or(s->receiveSquelchOn()), level);

    m_pendingNotification = QStringLiteral("sql_level:%1,%2;")
                                .arg(trx).arg(tciSqlDbFromLevel(level));
    return {};
}

void TciProtocol::queueSquelch(SliceModel* s, int trx, bool on, int level)
{
    QMetaObject::invokeMethod(s, [s, on, level, trx, pending = m_pendingSquelch]() {
        pending->erase(trx);
        s->setSquelch(on, level);
    }, Qt::QueuedConnection);
}

// ── Volume / Mute ──────────────────────────────────────────────────────────

// VOLUME is GLOBAL per TCI v2.0: the master output level (title bar slider);
// per-receiver volume is `rx_volume` (cmdRxVolume).
//   GET = `volume;`   SET = `volume:N;` (dB, -60..0; -60 = silence)
// Internally master volume is 0-100 % amplitude, so dB<->percent converts at
// the wire. Values >= 1 can't be dB and are taken as legacy percent;
// `volume:0` is 0 dB = full volume (muting is `mute:`). `volume:trx,N;` is
// accepted with the trx ignored. SET is stashed in m_pendingMasterVolume
// (TciProtocol doesn't own AudioEngine); TciServer forwards it to MainWindow
// like masterVolumeChanged.

int TciProtocol::volumeDbFromPercent(int pct)
{
    if (pct <= 0) return -60;
    if (pct > 100) pct = 100;
    const int db = static_cast<int>(std::lround(20.0 * std::log10(pct / 100.0)));
    return std::clamp(db, -60, 0);
}

int TciProtocol::volumePercentFromDb(double db)
{
    if (db <= -60.0) return 0;
    if (db > 0.0) db = 0.0;
    const int pct = static_cast<int>(std::lround(100.0 * std::pow(10.0, db / 20.0)));
    // Integer percent can't resolve below -40 dB; floor at 1 so only
    // -60 dB (the spec's explicit silence point) maps to mute.
    return std::clamp(pct, 1, 100);
}

QString TciProtocol::cmdVolume(const QStringList& args, bool /*isSet*/)
{
    if (args.isEmpty()) {
        // GET — the level of the output the operator hears, in dB.
        const int pct = activeOutputVolumePercent(m_model);
        return QStringLiteral("volume:%1;").arg(volumeDbFromPercent(pct));
    }

    // SET: spec form (1 arg) or legacy trx-prefixed (2+). An empty value
    // ("volume:" or "volume:0,") is malformed and dropped rather than read as 0 dB
    // = loudest (#4523). argToDouble also rejects "inf"/"nan". The percent branch
    // below stays lenient: bundled plugins send it.
    double val = 0.0;
    if (!argToDouble(args, args.size() == 1 ? 0 : 1, val)) {
        return {};
    }
    const int pct = (val >= 1.0)
        ? std::min(static_cast<int>(std::lround(val)), 100)  // legacy percent
        : volumePercentFromDb(val);                          // spec dB
    m_pendingMasterVolume = pct;

    // Echo in dB (round-tripped through the percent store so the echo
    // matches what a subsequent GET would return).
    m_pendingNotification =
        QStringLiteral("volume:%1;").arg(volumeDbFromPercent(pct));
    return {};
}

// ANAN fork build 914: TCI 2.1 / Thetis (handleMute) -- MUTE is the MAIN
// volume's mute, with no receiver: mute; reads, mute:true / mute:false sets
// (Thetis: MUT and MUT2 together, read as either of them). A receiver's own
// is RX_MUTE. mute; and mute:true; were dropped here (the first argument was
// taken for a trx), and every receiver's mute went out as mute:trx,state --
// which a TCI client reads as mute:<"0" = false>. The main mute is the mute of
// every receiver here; mute:trx and mute:trx,state are kept as before for the
// old AetherSDR clients. Changes reach the clients from TciServer (rx_mute
// per receiver, mute for the whole).
bool TciProtocol::anyTrxMuted(RadioModel* model)
{
    if (!model)
        return false;
    for (auto* s : model->slices()) {
        if (s && s->audioMute())
            return true;
    }
    return false;
}

QString TciProtocol::cmdMute(const QStringList& args, bool isSet)
{
    if (args.isEmpty())
        return QStringLiteral("mute:%1;").arg(anyTrxMuted(m_model) ? "true" : "false");
    if (args.size() == 1) {
        const QString v = args[0].trimmed().toLower();
        if (v == QLatin1String("true") || v == QLatin1String("false")) {
            if (!m_model) return {};
            const bool mute = (v == QLatin1String("true"));
            QMetaObject::invokeMethod(m_model, [model = m_model, mute]() {
                for (auto* sl : model->slices()) {
                    if (sl) sl->setAudioMute(mute);
                }
            }, Qt::QueuedConnection);
            return {};
        }
    }
    if (!isSet) {
        int trx = 0;
        if (argToInt(args, 0, trx)) {
            auto* s = sliceForTrx(trx);
            if (s) return QStringLiteral("mute:%1,%2;")
                              .arg(trx).arg(s->audioMute() ? "true" : "false");
        }
        return {};
    }

    if (args.size() < 2) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    bool mute = false;
    if (!argToBool(args, 1, mute)) return {};
    auto* s = sliceForTrx(trx);
    if (s) {
        QMetaObject::invokeMethod(s, [s, mute]() { s->setAudioMute(mute); },
                                  Qt::QueuedConnection);
    }
    // Build 914: no mute:trx,state echo -- TciServer sends rx_mute / mute.
    return {};
}

// ── AGC ────────────────────────────────────────────────────────────────────

QString TciProtocol::cmdAgcMode(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("agc_mode:%1,%2;")
                   .arg(trx).arg(tciAgcName(s->receiveAgcMode()));
    }

    if (args.size() < 2) return {};
    // ANAN fork build 887: the TCI / ExpertSDR / Thetis names (Thetis
    // tciModeToAgcMode): normal / med / medium = med, off / fixd / fixed =
    // off, custom = med; "normal" was passed on as a mode name and not set.
    QString mode = args[1].trimmed().toLower();
    if (mode == QLatin1String("normal") || mode == QLatin1String("medium") || mode == QLatin1String("custom"))
        mode = QStringLiteral("med");
    else if (mode == QLatin1String("fixd") || mode == QLatin1String("fixed"))
        mode = QStringLiteral("off");
    else if (mode != QLatin1String("off") && mode != QLatin1String("long") && mode != QLatin1String("slow")
             && mode != QLatin1String("med") && mode != QLatin1String("fast"))
        return {};
    // Map TCI AGC names to FlexRadio: off, slow, med, fast
    QMetaObject::invokeMethod(s, [s, mode]() { s->setAgcMode(mode); },
                              Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("agc_mode:%1,%2;")
                                .arg(trx).arg(tciAgcName(mode));
    return {};
}

QString TciProtocol::cmdAgcGain(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("agc_gain:%1,%2;")
                   .arg(trx).arg(s->receiveAgcThreshold());
    }

    if (args.size() < 2) return {};
    int gain = 0;
    if (!argToInt(args, 1, gain)) return {};
    gain = std::clamp(gain, -20, 120);   // build 915: TCI 2.1 / Thetis handleAgcGain
    QMetaObject::invokeMethod(s, [s, gain]() { s->setAgcThreshold(gain); },
                              Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("agc_gain:%1,%2;")
                                .arg(trx).arg(gain);
    return {};
}

// ── DSP toggles ────────────────────────────────────────────────────────────

QString TciProtocol::cmdRxNbEnable(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("rx_nb_enable:%1,%2;")
                   .arg(trx).arg(s->nbOn() ? "true" : "false");
    }

    if (args.size() < 2) return {};
    bool on = false;
    if (!argToBool(args, 1, on)) return {};
    QMetaObject::invokeMethod(s, [s, on]() { s->setNb(on); },
                              Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("rx_nb_enable:%1,%2;")
                                .arg(trx).arg(on ? "true" : "false");
    return {};
}

QString TciProtocol::cmdRxNrEnable(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("rx_nr_enable:%1,%2;")
                   .arg(trx).arg(trxNrOn(m_model, s) ? "true" : "false");
    }

    if (args.size() < 2) return {};
    bool on = false;
    if (!argToBool(args, 1, on)) return {};
    // ANAN fork build 914: on an ANAN the NR is the receiver applet's
    // per-receiver method (build 610, RadioModel::requestRadioNoiseReduction
    // -> MainWindow); TCI refused every ON below, as the radio has no
    // radio-side NR. The state goes to every client from TciServer's status
    // tick (it has no signal), so no echo here.
    if (m_model && m_model->isAnanRadio() && !m_model->radioSideNoiseReductionAvailable()) {
        QMetaObject::invokeMethod(s, [model = m_model, s, on]() {
            model->requestRadioNoiseReduction(s, on);
        }, Qt::QueuedConnection);
        return {};
    }
    // A radio with no radio-side NR (HL2, ANAN) cannot turn it on. TCI has no
    // error reply, so the refusal is the truth broadcast back: NR is off.
    if (on && m_model && !m_model->radioSideNoiseReductionAvailable()) {
        m_pendingNotification = QStringLiteral("rx_nr_enable:%1,false;").arg(trx);
        return {};
    }
    QMetaObject::invokeMethod(s, [s, on]() { s->setNr(on); },
                              Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("rx_nr_enable:%1,%2;")
                                .arg(trx).arg(on ? "true" : "false");
    return {};
}

QString TciProtocol::cmdRxAnfEnable(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("rx_anf_enable:%1,%2;")
                   .arg(trx).arg(s->anfOn() ? "true" : "false");
    }

    if (args.size() < 2) return {};
    bool on = false;
    if (!argToBool(args, 1, on)) return {};
    // Same refusal as rx_nr_enable, where the radio has no auto notch.
    if (on && m_model && !m_model->radioSideAutoNotchAvailable()) {
        m_pendingNotification = QStringLiteral("rx_anf_enable:%1,false;").arg(trx);
        return {};
    }
    QMetaObject::invokeMethod(s, [s, on]() { s->setAnf(on); },
                              Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("rx_anf_enable:%1,%2;")
                                .arg(trx).arg(on ? "true" : "false");
    return {};
}

QString TciProtocol::cmdRxApfEnable(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("rx_apf_enable:%1,%2;")
                   .arg(trx).arg(s->apfOn() ? "true" : "false");
    }

    if (args.size() < 2) return {};
    bool on = false;
    if (!argToBool(args, 1, on)) return {};
    QMetaObject::invokeMethod(s, [s, on]() { s->setApf(on); },
                              Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("rx_apf_enable:%1,%2;")
                                .arg(trx).arg(on ? "true" : "false");
    return {};
}

// ── AetherSDR extensions (slice quick-record record/play) ──────────────────

QString TciProtocol::cmdRxRecord(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("rx_record:%1,%2;")
                   .arg(trx).arg(s->recordOn() ? "true" : "false");
    }

    if (args.size() < 2) return {};
    bool on = false;
    if (!argToBool(args, 1, on)) return {};
    QMetaObject::invokeMethod(s, [s, on]() { s->setRecordOn(on); },
                              Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("rx_record:%1,%2;")
                                .arg(trx).arg(on ? "true" : "false");
    return {};
}

QString TciProtocol::cmdRxPlay(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("rx_play:%1,%2;")
                   .arg(trx).arg(s->playOn() ? "true" : "false");
    }

    if (args.size() < 2) return {};
    bool on = false;
    if (!argToBool(args, 1, on)) return {};
    QMetaObject::invokeMethod(s, [s, on]() { s->setPlayOn(on); },
                              Qt::QueuedConnection);

    m_pendingNotification = QStringLiteral("rx_play:%1,%2;")
                                .arg(trx).arg(on ? "true" : "false");
    return {};
}

// ── Spot injection ─────────────────────────────────────────────────────────

QString TciProtocol::cmdSpot(const QStringList& args)
{
    // spot:callsign,modulation,freq_hz,color,text
    if (!m_model || args.size() < 3) return {};

    QString callsign = args[0].trimmed();
    QString mode = args[1].trimmed();
    double freqHz = 0.0;
    if (!argToDouble(args, 2, freqHz) || callsign.isEmpty()) return {};

    QString color = (args.size() > 3) ? args[3].trimmed() : QString();
    QString comment = (args.size() > 4) ? args[4].trimmed() : QString();
    // ANAN fork build 914: TCI arg4 is the ARGB colour as a decimal number
    // (spot:RN6LHF,CW,7100000,16711680,...); the panadapter takes "#AARRGGBB"
    // only, so every TCI spot was drawn in the default colour. A colour with
    // no alpha (most clients send RGB) is made opaque.
    if (!color.isEmpty() && !color.startsWith(QLatin1Char('#'))) {
        bool ok = false;
        quint32 argb = color.toUInt(&ok);
        if (ok) {
            if ((argb >> 24) == 0)
                argb |= 0xFF000000u;
            color = QStringLiteral("#%1").arg(argb, 8, 16, QLatin1Char('0')).toUpper();
        } else {
            color.clear();
        }
    }

    QMap<QString, QString> kvs;
    kvs["callsign"] = callsign;
    kvs["rx_freq"] = QString::number(freqHz / 1e6, 'f', 6);
    kvs["mode"] = mode;
    kvs["source"] = "TCI";
    if (!color.isEmpty()) kvs["color"] = color;
    if (!comment.isEmpty()) kvs["comment"] = comment;
    kvs["lifetime_seconds"] = "1800";

    QMetaObject::invokeMethod(m_model, [model = m_model, kvs]() {
        // ANAN fork build 510: the TCI applet's "Spots" box. Read where the
        // spot is applied (the model's thread), so a spot queued just before
        // the box was cleared is dropped too.
        if (AppSettings::instance().value(QStringLiteral("TciSpotsEnabled"), QStringLiteral("True"))
                .toString() != QLatin1String("True"))
            return;
        // Build 550: the same station sent again on the same frequency is
        // the same spot -- the one on screen is replaced, so its time starts
        // anew (SpotModel stamps a spot when it is added) and repeats no
        // longer pile up. Before, every "spot:" added one more.
        {
            const QString call = kvs.value(QStringLiteral("callsign"));
            const double mhz = kvs.value(QStringLiteral("rx_freq")).toDouble();
            QList<int> same;
            const auto& spots = model->spotModel().spots();
            for (auto it = spots.cbegin(); it != spots.cend(); ++it) {
                if (it->source == QLatin1String("TCI")
                    && it->callsign.compare(call, Qt::CaseInsensitive) == 0
                    && std::abs(it->rxFreqMhz - mhz) < 0.001)
                    same.append(it.key());
            }
            for (int id : same)
                model->spotModel().removeSpot(id);
        }
        static int idx = 10000;
        model->spotModel().applySpotStatus(idx++, kvs);
    }, Qt::QueuedConnection);

    return {};
}

QString TciProtocol::cmdSpotDelete(const QStringList& args)
{
    // ANAN fork build 914: TCI 2.1 -- SPOT_DELETE:callsign; (one argument):
    // the TCI spots of that station go. It wanted callsign,frequency, so the
    // spec form was ignored; that form is kept.
    if (m_model && args.size() == 1 && !args[0].trimmed().isEmpty()) {
        const QString call = args[0].trimmed();
        QMetaObject::invokeMethod(m_model, [model = m_model, call]() {
            QList<int> gone;
            const auto& spots = model->spotModel().spots();
            for (auto it = spots.cbegin(); it != spots.cend(); ++it) {
                if (it->source == QLatin1String("TCI")
                    && it->callsign.compare(call, Qt::CaseInsensitive) == 0)
                    gone.append(it.key());
            }
            for (int id : gone)
                model->spotModel().removeSpot(id);
        }, Qt::QueuedConnection);
        return {};
    }
    if (!m_model || args.size() < 2) return {};
    QString callsign = args[0].trimmed();
    double freqHz = 0.0;
    if (!argToDouble(args, 1, freqHz)) return {};
    double freqMhz = freqHz / 1e6;

    QMetaObject::invokeMethod(m_model, [model = m_model, callsign, freqMhz]() {
        auto& sm = model->spotModel();
        for (auto it = sm.spots().begin(); it != sm.spots().end(); ++it) {
            if (it->callsign == callsign &&
                std::abs(it->rxFreqMhz - freqMhz) < 0.0001) {
                sm.removeSpot(it.key());
                break;
            }
        }
    }, Qt::QueuedConnection);

    return {};
}

QString TciProtocol::cmdSpotClear()
{
    if (!m_model) return {};
    QMetaObject::invokeMethod(m_model, [model = m_model]() {
        model->spotModel().clear();
    }, Qt::QueuedConnection);
    return {};
}

// ── CW macros ──────────────────────────────────────────────────────────────

// See the contract on cwMacrosTextFromArgs() in TciProtocol.h for why numeric
// first arguments fail closed while non-numeric ones retain compatibility.
QString TciProtocol::cwMacrosTextFromArgs(const QStringList& args, int trxCount)
{
    if (args.isEmpty()) {
        return {};
    }
    if (trxCount < 1) {
        trxCount = 1;
    }

    // A base-10 integer in the receiver slot is always an address. If it no
    // longer names a live advertised receiver, fail closed rather than
    // reinterpreting it as text and putting the stale index on the air.
    //
    // args.join(',') on the TAIL, not on everything: the join is what lets a
    // message legitimately CONTAIN commas (`cw_macros:0,CQ,CQ` keys "CQ,CQ"),
    // which is why the original code joined at all. Only the index was wrong.
    int trx = 0;
    if (argToInt(args, 0, trx)) {
        if (trx < 0 || trx >= trxCount) {
            return {};
        }
        return args.mid(1).join(',');
    }
    return args.join(',');
}

QString TciProtocol::cmdCwMacros(const QStringList& args)
{
    if (!m_model || args.isEmpty()) {
        return {};
    }

    // TciServer and RadioModel share the GUI thread. Resolve against the
    // receiver map now, while handling the command, so slice churn cannot
    // change how the same wire message is interpreted one event-loop turn
    // later. Only validated text crosses the queued boundary.
    const int trxCount = m_trxMap ? m_trxMap->trxCount(m_model)
                                  : static_cast<int>(m_model->slices().size());
    const QString text = cwMacrosTextFromArgs(args, trxCount);
    if (text.isEmpty()) {
        qCWarning(lcCat) << "TCI: cw_macros ignored \u2014 empty text or "
                            "invalid receiver index";
        return {};
    }

    qCInfo(lcCat).noquote() << "TCI: cw_macros" << args.join(QLatin1Char(','));
    QMetaObject::invokeMethod(m_model, [model = m_model, rawText = text]() {
        if (!model->hasRadioSideCwKeyer()) {
            qCWarning(lcCat) << "TCI: cw_macros ignored \u2014 radio has no "
                                "radio-side CW keyer";
            return;
        }
        // Build 896: TCI escapes, prosigns and '>' / '<' speed steps.
        const QString text = tciCwTextToKeyer(rawText, model->cwxModel().speedStep());
        qCInfo(lcCat).noquote() << "TCI: cw_macros ->" << text << "at"
                                << model->cwxModel().speed() << "WPM (macro speed)";
        const QString rejection = model->cwTextValidationError(text);
        if (!rejection.isEmpty()) {
            qCWarning(lcCat) << "TCI: cw_macros ignored:" << rejection;
            return;
        }
        sendCwTextAsPanel(model, text, "cw_macros");
    }, Qt::QueuedConnection);
    return {};
}

QString TciProtocol::cmdCwMacrosStop()
{
    if (!m_model) return {};
    QMetaObject::invokeMethod(m_model, [model = m_model]() {
        if (!model->hasRadioSideCwKeyer()) {
            return;
        }
        model->cwxModel().clearBuffer();
    }, Qt::QueuedConnection);
    return {};
}

// ── CW keyer (straight key via TCI) ────────────────────────────────────────

QString TciProtocol::cmdKeyer(const QStringList& args)
{
    // keyer:trx,state[,duration_ms]
    // state: true=key down, false=key up
    if (!m_model || args.size() < 2) return {};
    // Same fail-closed exemption as cmdTune: an unparseable state must mean
    // KEY UP, never "ignore and leave the key down" (Constitution VI).
    const bool down = tciTrueWord(args[1]);   // build 914: "1" too
    QMetaObject::invokeMethod(m_model, [model = m_model, down]() {
        model->sendCwKey(down);
    }, Qt::QueuedConnection);
    return {};
}

// Global command — see the note above cmdCwMacrosSpeed.
QString TciProtocol::cmdCwKeyerSpeed(const QStringList& args, bool /*isSet*/)
{
    if (args.isEmpty()) {
        int wpm = m_model ? m_model->transmitModel().cwSpeed() : 20;
        return QStringLiteral("cw_keyer_speed:%1;").arg(wpm);
    }
    if (!m_model) return {};
    qCInfo(lcCat).noquote() << "TCI: cw_keyer_speed" << args.join(QLatin1Char(','));   // build 896
    int wpm = 0;
    if (!argToInt(args, args.size() == 1 ? 0 : 1, wpm)) return {};
    if (wpm < m_model->cwTextMinWpm() || wpm > m_model->cwTextMaxWpm()) return {};
    QMetaObject::invokeMethod(m_model, [model = m_model, wpm]() {
        model->transmitModel().setCwSpeed(wpm);
    }, Qt::QueuedConnection);
    return {};   // build 909: broadcast to every client by TciServer
}

// Global command — see the note above cmdCwMacrosSpeed.
QString TciProtocol::cmdCwMacrosDelay(const QStringList& args, bool /*isSet*/)
{
    // Delay before CW TX starts (ms). FlexRadio has cw_delay.
    static int delay = 0;
    if (args.isEmpty())
        return QStringLiteral("cw_macros_delay:%1;").arg(delay);
    if (!argToInt(args, args.size() == 1 ? 0 : 1, delay)) return {};
    if (m_model) {
        QString cmd = QStringLiteral("cw delay %1").arg(delay);
        QMetaObject::invokeMethod(m_model, [model = m_model, cmd]() {
            model->sendCmdPublic(cmd, nullptr);
        }, Qt::QueuedConnection);
    }
    m_pendingNotification = QStringLiteral("cw_macros_delay:%1;").arg(delay);
    return {};
}

// Global command — see the note above cmdMonEnable. Same boolean shape.
QString TciProtocol::cmdCwTerminal(const QStringList& args, bool /*isSet*/)
{
    static bool terminal = false;
    if (args.isEmpty())
        return QStringLiteral("cw_terminal:%1;").arg(terminal ? "true" : "false");
    // argToBool leaves `terminal` untouched when the argument is unparseable,
    // so a dropped SET keeps the last good value rather than resetting it.
    if (!argToBool(args, args.size() == 1 ? 0 : 1, terminal)) return {};
    return {};
}

// ── DDS / IF ───────────────────────────────────────────────────────────────

QString TciProtocol::cmdDds(const QStringList& args, bool isSet)
{
    // DDS = center frequency of the receiver (panadapter center, not the VFO).
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("dds:%1,%2;").arg(trx).arg(ddsCenterHz(m_model, s));
    }

    if (args.size() < 2) return {};
    // ANAN fork build 913: TCI 2.1 -- DDS is the receiver's hardware tuning
    // (its DDC), bidirectional. As Thetis (handleDDS): the DDS moves and the
    // VFO with it by the same amount, so its IF stays. Here the VFO is
    // tuned by that amount; the DDC follows the receiver (CTUN off, or a VFO
    // that leaves the captured band) and dds: reports where it went.
    if (m_model && m_model->isAnanRadio()) {
        long long hz = 0;
        if (!argToLongLong(args, 1, hz) || hz <= 0) return {};
        const long long delta = hz - ddsCenterHz(m_model, s);
        if (delta == 0) return {};
        const double mhz = s->frequency() + static_cast<double>(delta) / 1.0e6;
        if (mhz <= 0.0) return {};
        QMetaObject::invokeMethod(s, [s, mhz]() { s->setFrequency(mhz); }, Qt::QueuedConnection);
        return {};
    }
    // DDS set changes the panadapter center, not the VFO — acknowledge only
    return {};
}

QString TciProtocol::cmdIf(const QStringList& args, bool isSet)
{
    // IF offset — RIT equivalent in TCI
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    // ANAN fork build 911 / 913: TCI 2.1 "IF -- frequency control of the IF
    // tuning filter within a panorama": the channel's offset from the DDS
    // (the receiver's DDC frequency, build 912), within IF_LIMITS. GET
    // answers it, SET tunes that VFO to DDS + IF (Thetis handleIF). Not the
    // RIT. No CW tone in it: the protocol has no pitch parameter, and Thetis
    // takes its DSP pitch shift out of RXOsc so that IF = VFO - DDS.
    if (m_model && m_model->isAnanRadio()) {
        int channel = 0;
        if (args.size() >= 2 && !argToInt(args, 1, channel))
            return {};
        if (channel < 0 || channel > 1)
            return {};
        SliceModel* v = sliceForVfo(trx, channel);
        if (!v) return {};
        const long long dds = ddsCenterHz(m_model, v);
        if (!isSet || args.size() < 3) {
            return QStringLiteral("if:%1,%2,%3;")
                       .arg(trx).arg(channel).arg(mhzToHz(v->frequency()) - dds);
        }
        long long ifHz = 0;
        if (!argToLongLong(args, 2, ifHz)) return {};
        const double mhz = static_cast<double>(dds + ifHz) / 1.0e6;
        if (mhz <= 0.0) return {};
        QMetaObject::invokeMethod(v, [v, mhz]() { v->setFrequency(mhz); }, Qt::QueuedConnection);
        return {};
    }

    if (!isSet) {
        return QStringLiteral("if:%1,0,%2;")
                   .arg(trx).arg(s->ritOn() ? s->ritFreq() : 0);
    }

    if (args.size() < 3) return {};
    int offset = 0;
    if (!argToInt(args, 2, offset)) return {};
    const bool on = (offset != 0);
    QMetaObject::invokeMethod(s, [s, on, offset]() { s->setRit(on, offset); },
                              Qt::QueuedConnection);
    return {};
}

// ── Per-receiver audio ─────────────────────────────────────────────────────

QString TciProtocol::cmdRxChannelEnable(const QStringList& args, bool isSet)
{
    // ANAN fork build 914: TCI 2.1 -- read rx_channel_enable:trx,channel;,
    // set rx_channel_enable:trx,channel,state;, reply always with all three.
    // The read (two arguments) was taken for a set and dropped, and the
    // one-argument reply had no channel. Channel A is always on; on an ANAN
    // channel B of trx 0 is VFO B -- the trx 1 receiver (build 910, as
    // Thetis' sub receiver / RX2), of the other receivers there is none. The
    // receivers are opened in the program: a set is answered with the state.
    Q_UNUSED(isSet);
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx) || trx < 0) return {};
    int channel = 0;
    if (args.size() >= 2 && (!argToInt(args, 1, channel) || channel < 0 || channel > 1))
        return {};
    if (args.size() >= 3) {
        bool wanted = false;
        if (!argToBool(args, 2, wanted)) return {};
    }
    bool on = true;
    if (channel == 1 && m_model && m_model->isAnanRadio()) {
        on = trx == 0
            && (m_trxMap ? m_trxMap->sliceForTrxStrict(m_model, 1)
                         : resolveSliceForTrxStrict(m_model, 1)) != nullptr;
    }
    return QStringLiteral("rx_channel_enable:%1,%2,%3;")
        .arg(trx).arg(channel).arg(on ? "true" : "false");
}

QString TciProtocol::cmdRxVolume(const QStringList& args, bool /*isSet*/)
{
    // ANAN fork build 887 (operator, 28.11: "TCI works a bit wrong, and
    // some programs do not connect at all"). TCI / ExpertSDR / Thetis:
    // rx_volume:trx,channel,dB (-60 .. 0); a GET is rx_volume:trx,channel;
    // (Thetis TCIServer.cs handleRxVolume). The old form read the second
    // field as a percent -- a client's GET "rx_volume:0,0;" set receiver A's
    // volume to 0. Channel 1 is the receiver's sub receiver (A' / B') when
    // there is one. The old "rx_volume:trx,percent" (a percent above 1, which
    // a channel number cannot be) is still accepted.
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    SliceModel* main = sliceForTrx(trx);
    if (!main) return {};

    int legacyPct = -1;
    int channel = 0;
    if (args.size() >= 2) {
        int v = 0;
        if (!argToInt(args, 1, v)) return {};
        if (args.size() == 2 && v > 1) legacyPct = v;   // old AetherSDR form
        else channel = v;
    }
    if (channel < 0 || channel > 1) return {};
    if (legacyPct >= 0) {
        const float gain = static_cast<float>(qBound(0, legacyPct, 100));
        QMetaObject::invokeMethod(main, [main, gain]() { main->setAudioGain(gain); },
                                  Qt::QueuedConnection);
        m_pendingNotification = QStringLiteral("rx_volume:%1,0,%2;")
                                    .arg(trx).arg(volumeDbFromPercent(static_cast<int>(gain)));
        return {};
    }
    SliceModel* s = main;
    if (channel == 1 && m_model && (main->sliceId() == 0 || main->sliceId() == 1)) {
        if (SliceModel* sub = m_model->slice(6 + main->sliceId()))
            s = sub;
    }

    if (args.size() <= 2) {
        return QStringLiteral("rx_volume:%1,%2,%3;")
                   .arg(trx).arg(channel)
                   .arg(volumeDbFromPercent(static_cast<int>(std::lround(s->audioGain()))));
    }

    double db = 0.0;
    if (!argToDouble(args, 2, db)) return {};
    const int pct = volumePercentFromDb(db);
    const float gain = static_cast<float>(db <= -60.0 ? 0 : pct);
    QMetaObject::invokeMethod(s, [s, gain]() { s->setAudioGain(gain); },
                              Qt::QueuedConnection);
    m_pendingNotification = QStringLiteral("rx_volume:%1,%2,%3;")
                                .arg(trx).arg(channel)
                                .arg(volumeDbFromPercent(static_cast<int>(gain)));
    return {};
}

QString TciProtocol::cmdRxMute(const QStringList& args, bool isSet)
{
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("rx_mute:%1,%2;")
                   .arg(trx).arg(s->audioMute() ? "true" : "false");
    }

    if (args.size() < 2) return {};
    bool mute = false;
    if (!argToBool(args, 1, mute)) return {};
    QMetaObject::invokeMethod(s, [s, mute]() { s->setAudioMute(mute); },
                              Qt::QueuedConnection);
    m_pendingNotification = QStringLiteral("rx_mute:%1,%2;")
                                .arg(trx).arg(mute ? "true" : "false");
    return {};
}

QString TciProtocol::cmdRxBalance(const QStringList& args, bool /*isSet*/)
{
    // RX audio balance — maps to slice audioPan (0=left, 50=center, 100=right)
    // ANAN fork build 887: TCI / Thetis rx_balance:trx,channel,value (-40 ..
    // +40); a GET is rx_balance:trx,channel;. The second field used to be
    // read as the balance (a GET "rx_balance:0,0;" centred it). The old
    // "rx_balance:trx,value" (a value other than 0 / 1) is still accepted,
    // with its old scale (pan - 50).
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    SliceModel* main = sliceForTrx(trx);
    if (!main) return {};

    int channel = 0;
    if (args.size() == 2) {
        int v = 0;
        if (!argToInt(args, 1, v)) return {};
        if (v != 0 && v != 1) {   // old AetherSDR form: the balance itself
            const int flexPan = qBound(0, v + 50, 100);
            QMetaObject::invokeMethod(main, [main, flexPan]() { main->setAudioPan(flexPan); },
                                      Qt::QueuedConnection);
            m_pendingNotification = QStringLiteral("rx_balance:%1,0,%2;")
                                        .arg(trx).arg(qBound(-40, static_cast<int>(std::lround((flexPan - 50) * 0.8)), 40));
            return {};
        }
        channel = v;
    } else if (args.size() >= 3) {
        if (!argToInt(args, 1, channel) || channel < 0 || channel > 1) return {};
    }
    SliceModel* s = main;
    if (channel == 1 && m_model && (main->sliceId() == 0 || main->sliceId() == 1)) {
        if (SliceModel* sub = m_model->slice(6 + main->sliceId()))
            s = sub;
    }

    if (args.size() <= 2) {
        const int tciBalance = qBound(-40, static_cast<int>(std::lround((s->audioPan() - 50) * 0.8)), 40);
        return QStringLiteral("rx_balance:%1,%2,%3;").arg(trx).arg(channel).arg(tciBalance);
    }

    double balance = 0.0;
    if (!argToDouble(args, 2, balance)) return {};
    balance = std::clamp(balance, -40.0, 40.0);
    const int flexPan = qBound(0, static_cast<int>(std::lround(50.0 + balance / 0.8)), 100);
    QMetaObject::invokeMethod(s, [s, flexPan]() { s->setAudioPan(flexPan); },
                              Qt::QueuedConnection);
    m_pendingNotification = QStringLiteral("rx_balance:%1,%2,%3;")
                                .arg(trx).arg(channel).arg(static_cast<int>(std::lround(balance)));
    return {};
}

// ── Monitor ────────────────────────────────────────────────────────────────

// Global command — see the note above cmdCwMacrosSpeed. This is the boolean
// half of the same defect: `mon_enable:true;` is one argument, so the
// trx-shaped `isSet` read it as a GET and the enable was silently discarded,
// while `mon_enable:0,true;` took the SET branch and read args[0] — the trx
// slot, "0" — as the state, so it DISABLED the monitor.
QString TciProtocol::cmdMonEnable(const QStringList& args, bool /*isSet*/)
{
    if (!m_model) return {};
    if (args.isEmpty()) {
        return QStringLiteral("mon_enable:%1;")
                   .arg(m_model->transmitModel().sbMonitor() ? "true" : "false");
    }
    bool on = false;
    if (!argToBool(args, args.size() == 1 ? 0 : 1, on)) return {};
    QMetaObject::invokeMethod(m_model, [model = m_model, on]() {
        model->transmitModel().setSbMonitor(on);
    }, Qt::QueuedConnection);
    m_pendingNotification = QStringLiteral("mon_enable:%1;")
                                .arg(on ? "true" : "false");
    return {};
}

// Global command — see the note above cmdCwMacrosSpeed.
QString TciProtocol::cmdMonVolume(const QStringList& args, bool /*isSet*/)
{
    // ANAN fork build 887: TCI / Thetis mon_volume is in dB (-60 .. 0), as
    // volume; the monitor gain here is 0-100. A value >= 1 cannot be dB and
    // is taken as the old percent, as cmdVolume does.
    if (!m_model) return {};
    if (args.isEmpty()) {
        return QStringLiteral("mon_volume:%1;")
                   .arg(volumeDbFromPercent(m_model->transmitModel().monGainSb()));
    }
    double val = 0.0;
    if (!argToDouble(args, args.size() == 1 ? 0 : 1, val)) return {};
    const int vol = (val >= 1.0) ? std::min(static_cast<int>(std::lround(val)), 100)
                                 : (val <= -60.0 ? 0 : volumePercentFromDb(val));
    QMetaObject::invokeMethod(m_model, [model = m_model, vol]() {
        model->transmitModel().setMonGainSb(vol);
    }, Qt::QueuedConnection);
    m_pendingNotification = QStringLiteral("mon_volume:%1;").arg(volumeDbFromPercent(vol));
    return {};
}

// ── DSP parameters ─────────────────────────────────────────────────────────

QString TciProtocol::cmdRxNbParam(const QStringList& args, bool isSet)
{
    // NB parameter — maps to slice nbLevel (0–100)
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    auto* s = sliceForTrx(trx);
    if (!s) return {};

    if (!isSet) {
        return QStringLiteral("rx_nb_param:%1,0,%2;")
                   .arg(trx).arg(s->nbLevel());
    }

    if (args.size() < 3) return {};
    int level = 0;
    if (!argToInt(args, 2, level)) return {};
    QMetaObject::invokeMethod(s, [s, level]() { s->setNbLevel(level); },
                              Qt::QueuedConnection);
    m_pendingNotification = QStringLiteral("rx_nb_param:%1,0,%2;")
                                .arg(trx).arg(level);
    return {};
}

// ANAN fork build 915: as Thetis (handleRxBinEnable: GetBin / SetBin per
// receiver) -- on an ANAN the RX applet's BIN of that receiver
// (AnanUiState::binaural, receivers 1 and 2, as the MIDI rx.binaural).
static int ananBinauralRx(const SliceModel* s)
{
    if (!s)
        return -1;
    if (s->sliceId() == 6 || s->sliceId() == 7)
        return -1;   // a sub receiver: BIN is the main receiver's pair
    int rx = anan::AnanUiState::instance().rxForPan(s->panId());
    if (rx < 0 || rx > 3)
        rx = std::clamp(s->sliceId(), 0, 3);
    return rx >= 0 && rx <= 1 ? rx : -1;
}

QString TciProtocol::cmdRxBinEnable(const QStringList& args, bool isSet)
{
    // Binaural — no direct FlexRadio equivalent, acknowledge only
    static bool binEnabled = false;
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    if (m_model && m_model->isAnanRadio()) {
        const int rx = ananBinauralRx(sliceForTrx(trx));
        if (rx < 0)
            return {};
        if (!isSet || args.size() < 2) {
            return QStringLiteral("rx_bin_enable:%1,%2;")
                .arg(trx).arg(anan::AnanUiState::instance().binaural[rx] ? "true" : "false");
        }
        bool on = false;
        if (!argToBool(args, 1, on)) return {};
        QMetaObject::invokeMethod(m_model, [rx, on]() {
            anan::AnanUiState::instance().setBinaural(rx, on);
        }, Qt::QueuedConnection);
        m_pendingNotification = QStringLiteral("rx_bin_enable:%1,%2;").arg(trx).arg(on ? "true" : "false");
        return QStringLiteral("rx_bin_enable:%1,%2;").arg(trx).arg(on ? "true" : "false");
    }
    if (!isSet)
        return QStringLiteral("rx_bin_enable:%1,%2;")
                   .arg(trx).arg(binEnabled ? "true" : "false");
    if (args.size() < 2) return {};
    if (!argToBool(args, 1, binEnabled)) return {};
    return {};
}

QString TciProtocol::cmdRxAncEnable(const QStringList& args, bool isSet)
{
    // Adaptive Noise Cancellation — no direct FlexRadio equivalent
    static bool ancEnabled = false;
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    if (!isSet)
        return QStringLiteral("rx_anc_enable:%1,%2;")
                   .arg(trx).arg(ancEnabled ? "true" : "false");
    if (args.size() < 2) return {};
    if (!argToBool(args, 1, ancEnabled)) return {};
    return {};
}

QString TciProtocol::cmdRxDseEnable(const QStringList& args, bool isSet)
{
    // Digital Surround Effect — no direct FlexRadio equivalent
    static bool dseEnabled = false;
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    if (!isSet)
        return QStringLiteral("rx_dse_enable:%1,%2;")
                   .arg(trx).arg(dseEnabled ? "true" : "false");
    if (args.size() < 2) return {};
    if (!argToBool(args, 1, dseEnabled)) return {};
    return {};
}

QString TciProtocol::cmdRxNfEnable(const QStringList& args, bool isSet)
{
    // Notch filter module — maps to TNF global enable
    // For now, acknowledge only (TNF is per-notch, not a global toggle in the
    // same way)
    // ANAN fork build 915: as Thetis (handleRxNfEnable: TNFActive) -- the
    // notches' global enable (TnfModel, the radio's or the host DSP's).
    if (args.isEmpty()) return {};
    int trx = 0;
    if (!argToInt(args, 0, trx)) return {};
    if (!m_model || !sliceForTrx(trx)) return {};
    if (!isSet || args.size() < 2)
        return QStringLiteral("rx_nf_enable:%1,%2;")
                   .arg(trx).arg(m_model->tnfModel().globalEnabled() ? "true" : "false");
    bool on = false;
    if (!argToBool(args, 1, on)) return {};
    QMetaObject::invokeMethod(m_model, [model = m_model, on]() {
        model->tnfModel().requestGlobalTnfEnabled(on);
    }, Qt::QueuedConnection);
    m_pendingNotification = QStringLiteral("rx_nf_enable:%1,%2;").arg(trx).arg(on ? "true" : "false");
    return QStringLiteral("rx_nf_enable:%1,%2;").arg(trx).arg(on ? "true" : "false");
}

// ── Digital mode offsets ───────────────────────────────────────────────────

// Global command — see the note above cmdCwMacrosSpeed. digl_offset takes no
// trx (it hardcodes sliceForTrx(0)), so the dispatcher's trx-shaped `isSet`
// was wrong in both directions here too: `digl_offset:500;` read as a GET and
// discarded the 500, and `digl_offset:0,500;` set the offset to the trx slot
// and broadcast "digl_offset:0;". Fifth and sixth instances of the same
// defect, found in the #4867 review.
QString TciProtocol::cmdDiglOffset(const QStringList& args, bool /*isSet*/)
{
    if (!m_model) return {};
    auto* s = sliceForTrx(0);
    if (!s) return {};

    if (args.isEmpty())
        return QStringLiteral("digl_offset:%1;").arg(s->diglOffset());

    int hz = 0;
    if (!argToInt(args, args.size() == 1 ? 0 : 1, hz)) return {};
    hz = std::clamp(hz, 0, 4000);   // build 914: TCI 2.1 / Thetis, 0 .. 4 kHz
    QMetaObject::invokeMethod(s, [s, hz]() { s->setDiglOffset(hz); },
                              Qt::QueuedConnection);
    m_pendingNotification = QStringLiteral("digl_offset:%1;").arg(hz);
    return {};
}

// Global command — see the note above cmdDiglOffset.
QString TciProtocol::cmdDiguOffset(const QStringList& args, bool /*isSet*/)
{
    if (!m_model) return {};
    auto* s = sliceForTrx(0);
    if (!s) return {};

    if (args.isEmpty())
        return QStringLiteral("digu_offset:%1;").arg(s->diguOffset());

    int hz = 0;
    if (!argToInt(args, args.size() == 1 ? 0 : 1, hz)) return {};
    hz = std::clamp(hz, 0, 4000);   // build 914: TCI 2.1 / Thetis, 0 .. 4 kHz
    QMetaObject::invokeMethod(s, [s, hz]() { s->setDiguOffset(hz); },
                              Qt::QueuedConnection);
    m_pendingNotification = QStringLiteral("digu_offset:%1;").arg(hz);
    return {};
}

// ── Focus / TX frequency ───────────────────────────────────────────────────

// `active_slice:<trx>;` — AetherSDR extension (#4160), read-only: reports the
// GUI-focused slice so control surfaces can follow it. (`set_in_focus` is the
// opposite direction.) SET (2+ args) is ignored: focus is GUI-owned and
// remote focus-steal would need an RFC. A 1-arg form is answered as a GET,
// since that's what clients shaped like `rx_mute:0;` send.
QString TciProtocol::cmdActiveSlice(const QStringList& args)
{
    if (args.size() >= 2) return {};   // SET — ignored, see above
    int trx = -1;
    QString letter;
    if (!resolveActiveSlice(trx, letter)) return {};
    return QStringLiteral("active_slice:%1,%2;").arg(trx).arg(letter);
}

QString TciProtocol::cmdSetInFocus()
{
    // ANAN fork build 915: as Thetis (handleSetInFocus: console.Focus()) --
    // the main window comes to the front (TciServer -> focusRequested).
    m_pendingFocus = true;
    return {};
}

QString TciProtocol::cmdTxFrequency()
{
    if (!m_model) return {};
    // Find TX slice frequency
    for (auto* s : m_model->slices()) {
        if (s->isTxSlice()) {
            long long hz = static_cast<long long>(std::round(s->frequency() * 1e6));
            return QStringLiteral("tx_frequency:%1;").arg(hz);
        }
    }
    return {};
}

} // namespace AetherSDR

#endif // HAVE_WEBSOCKETS
