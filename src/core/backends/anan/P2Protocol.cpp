#include "core/backends/anan/P2Protocol.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace AetherSDR::anan {

namespace {

std::uint16_t readU16be(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t readU32be(const std::uint8_t* p) noexcept
{
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16)
         | (static_cast<std::uint32_t>(p[2]) << 8)  |  static_cast<std::uint32_t>(p[3]);
}

void writeU16be(std::uint8_t* p, std::uint16_t v) noexcept
{
    p[0] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    p[1] = static_cast<std::uint8_t>(v & 0xFF);
}

void writeU32be(std::uint8_t* p, std::uint32_t v) noexcept
{
    p[0] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<std::uint8_t>(v & 0xFF);
}

// Sign-extend a 24-bit two's-complement value carried in the low 24 bits of
// a 32-bit int.
int signExtend24(std::int32_t raw) noexcept
{
    if (raw & 0x800000)
        raw -= (1 << 24);
    return raw;
}

}  // namespace

std::optional<BoardProfile> boardProfileFor(std::uint8_t boardId) noexcept
{
    BoardProfile p;
    p.boardId = boardId;
    switch (boardId) {
    case kBoardIdAngelia:
        p.modelName = "ANAN-100D";
        return p;   // the defaults ARE the ANGELIA profile
    case kBoardIdOrion:
        p.modelName = "ANAN-200D";
        return p;   // same front end and DDC plan as ANGELIA
    case kBoardIdHermes:
    case kBoardIdHermesII:
        // One ADC, classic Alex (HPF + the TX LPF in the receive path), the
        // receivers from DDC0 (Thetis UpdateDDCs HERMES/ANAN10/ANAN100:
        // RX1 = DDC0, RX2 = DDC1; deskHPSDR's ddc = 0 for these).
        p.modelName = boardId == kBoardIdHermes ? "ANAN-100" : "ANAN-100B";
        p.rxDdcBase = 0;
        p.numAdcs = 1;
        p.psSupported = false;
        p.odysseyStatus = false;
        return p;
    case kBoardIdOrion2:
    case kBoardIdSaturn:
    case kBoardIdSaturnMkII:
        // Band-pass filters for both ADCs, Alex0 and Alex1 enabled (deskHPSDR
        // general_buffer[59] = 0x03), the receivers on DDC2/DDC3 and
        // PureSignal on DDC0/DDC1 exactly as ANGELIA (Thetis UpdateDDCs puts
        // the ANAN-100D/200D/7000D/8000D/G2/G2-1K in one case).
        p.modelName = boardId == kBoardIdOrion2 ? "ANAN-7000DLE" : "ANAN-G2";
        p.alexScheme = AlexScheme::Orion2BandPass;
        p.alexEnableMask = 0x03;
        p.hasSpeakerAmpMute = true;
        p.hasAdc1FilterBank = true;
        p.odysseyStatus = false;
        return p;
    case kBoardIdHermesLite:
        // ANAN fork build 723: Hermes-Lite 2 -- one ADC (AD9866), no Alex, the
        // receivers from DDC0 as on the Hermes boards (MI0BOT's Thetis puts it
        // in UpdateDDCs' HERMES case). Build 744: PureSignal over Protocol 1
        // (P2Transport::configureSession sets psSupported for every P1 board).
        p.modelName = "Hermes-Lite 2";
        p.rxDdcBase = 0;
        p.numAdcs = 1;
        p.alexScheme = AlexScheme::None;
        p.alexEnableMask = 0;
        p.psSupported = false;
        p.odysseyStatus = false;
        return p;
    case kBoardIdHermesC10:
        // ANAN-G2E: one ADC with the 7000-style band-pass bank (deskHPSDR
        // NEW_DEVICE_G2E), receivers from DDC0 like the Hermes boards.
        p.modelName = "ANAN-G2E";
        p.rxDdcBase = 0;
        p.numAdcs = 1;
        p.alexScheme = AlexScheme::Orion2BandPass;
        p.psSupported = false;
        p.odysseyStatus = false;
        return p;
    default:
        return std::nullopt;
    }
}

namespace {

// Thetis console.cs computeAlexFwdPower / computeRefPower, by model.
constexpr CouplerCal kFwd100{0.095, 0.095, 3.3, 6};
constexpr CouplerCal kRev100{0.095, 0.5, 3.3, 3};
constexpr CouplerCal kFwdDefault{0.09, 0.09, 3.3, 6};
constexpr CouplerCal kRevDefault{0.09, 0.09, 3.3, 3};
constexpr CouplerCal kFwd200{0.108, 0.108, 5.0, 4};
constexpr CouplerCal kRev200{0.108, 0.5, 5.0, 2};
constexpr CouplerCal kFwd7000{0.12, 0.12, 5.0, 32};
constexpr CouplerCal kRev7000{0.15, 0.7, 5.0, 28};
constexpr CouplerCal kFwd8000{0.08, 0.08, 5.0, 18};
constexpr CouplerCal kRev8000{0.08, 0.08, 5.0, 16};

ModelTraits traits(AnanModel m, const char* key, std::uint8_t board, CouplerCal fwd,
                   CouplerCal rev) noexcept
{
    ModelTraits t;
    t.model = m;
    t.key = key;
    t.boardId = board;
    t.fwd = fwd;
    t.rev = rev;
    return t;
}

const std::array<ModelTraits, kAnanModelCount>& allTraits() noexcept
{
    static const std::array<ModelTraits, kAnanModelCount> table = [] {
        std::array<ModelTraits, kAnanModelCount> a{};
        a[0] = traits(AnanModel::Anan10, "ANAN-10", kBoardIdHermes, kFwdDefault, kRevDefault);
        a[1] = traits(AnanModel::Anan100, "ANAN-100", kBoardIdHermes, kFwd100, kRev100);
        a[2] = traits(AnanModel::Anan10E, "ANAN-10E", kBoardIdHermesII, kFwdDefault, kRevDefault);
        a[3] = traits(AnanModel::Anan100B, "ANAN-100B", kBoardIdHermesII, kFwd100, kRev100);
        a[4] = traits(AnanModel::Anan100D, "ANAN-100D", kBoardIdAngelia, kFwd100, kRev100);
        a[5] = traits(AnanModel::Anan200D, "ANAN-200D", kBoardIdOrion, kFwd200, kRev200);
        a[5].orionMic = true;
        a[6] = traits(AnanModel::Anan7000DLE, "ANAN-7000DLE", kBoardIdOrion2, kFwd7000, kRev7000);
        a[7] = traits(AnanModel::Anan8000DLE, "ANAN-8000DLE", kBoardIdOrion2, kFwd8000, kRev8000);
        a[8] = traits(AnanModel::OrionMkII, "Orion MkII", kBoardIdOrion2, kFwd8000, kRev8000);
        a[9] = traits(AnanModel::AnvelinaPro3, "Anvelina Pro3", kBoardIdOrion2, kFwd7000, kRev7000);
        a[10] = traits(AnanModel::AnanG2, "ANAN-G2", kBoardIdSaturn, kFwd7000, kRev7000);
        a[11] = traits(AnanModel::AnanG2_1K, "ANAN-G2-1K", kBoardIdSaturn, kFwd7000, kRev7000);
        a[12] = traits(AnanModel::AnanG2E, "ANAN-G2E", kBoardIdHermesC10, kFwd7000, kRev7000);
        for (int i = 6; i <= 12; ++i) {
            ModelTraits& t = a[std::size_t(i)];
            // Thetis HasVolts / HasAmps: 7000D, 8000D, Anvelina, G2, G2-1K, G2E
            // (not the plain Orion MkII).
            const bool va = t.model != AnanModel::OrionMkII;
            t.volts = va ? VoltsSource::PaUserAdc0 : VoltsSource::HermesSupply;
            t.hasAmps = va;
            t.orionMic = t.model != AnanModel::AnanG2E;
            t.rxMeterOffsetDb = 4.841644;   // Thetis: 7000D/8000D/MkII/Anvelina
        }
        // GetDefaultVoltCalibration: 7000D/Anvelina 340 mV / 88 mV per A;
        // G2/G2-1K 0 / 66.23; the rest 360 / 120.
        a[6].ampVoffMv = a[9].ampVoffMv = 340.0;
        a[6].ampSensMvPerA = a[9].ampSensMvPerA = 88.0;
        for (int i : {10, 11}) {
            a[std::size_t(i)].ampVoffMv = 0.001;
            a[std::size_t(i)].ampSensMvPerA = 66.23;
            a[std::size_t(i)].xlrMic = true;
            a[std::size_t(i)].rxMeterOffsetDb = -4.476;
        }
        // G2E: 3.3 V slow ADCs (deskHPSDR rx_panadapter.c).
        a[12].userAdcRefVolts = 3.3;
        a[12].rxMeterOffsetDb = 0.98;
        // Build 578: Odyssey-3 -- everything as the ANAN-100D (a[4]) but its
        // name and its 50 W rating.
        a[13] = a[4];
        a[13].model = AnanModel::Odyssey3;
        a[13].key = "Odyssey-3";
        a[13].ratedWatts = 50;
        // Build 723: Hermes-Lite 2, 5 W. Its power telemetry is not the Alex
        // coupler's (MI0BOT's Thetis has its own formula; the transmit stage).
        // Build 725, transmit: deskHPSDR's coupler fit for the HL2 ("a fit to
        // the HL2FilterE3 data in Quisk", the same for forward and reverse):
        // V = (raw + 34) / 4095 * 3.3, W = V^2 / 1.52. PA current on the
        // reverse word's partner (C0 addr 2 C3/C4), MI0BOT's Thetis: 3.26 V
        // ADC, x50 sense amplifier, 0.04 ohm, a 1000 / 1270 divider -- as
        // (mV - 0) / 1574.8 mV per A; the temperature on the exciter word.
        constexpr CouplerCal kHl2{1.52, 1.52, 3.3, -34};
        a[14] = traits(AnanModel::HermesLite2, "Hermes-Lite 2", kBoardIdHermesLite, kHl2, kHl2);
        a[14].ratedWatts = 5;
        a[14].hasAmps = true;
        a[14].userAdcRefVolts = 3.26 * 4095.0 / 4096.0;
        a[14].ampVoffMv = 0.0;
        a[14].ampSensMvPerA = 50.0 * 0.04 * 1000.0 / 1.27;   // 1574.8 mV per A
        a[14].hasSupplyVolts = false;
        a[14].hasPaTemp = true;
        a[14].swapFwdRevIfReversed = true;
        return a;
    }();
    return table;
}

}  // namespace

const ModelTraits& modelTraits(AnanModel m) noexcept
{
    const int i = std::clamp(static_cast<int>(m), 0, kAnanModelCount - 1);
    return allTraits()[static_cast<std::size_t>(i)];
}

std::vector<AnanModel> modelsForBoard(std::uint8_t boardId)
{
    std::vector<AnanModel> out;
    const std::uint8_t b = boardId == kBoardIdSaturnMkII ? kBoardIdSaturn : boardId;
    const AnanModel def = defaultModelFor(boardId);
    for (const ModelTraits& t : allTraits()) {
        if (t.boardId == b)
            out.push_back(t.model);
    }
    // The default first.
    std::stable_partition(out.begin(), out.end(), [def](AnanModel m) { return m == def; });
    return out;
}

AnanModel defaultModelFor(std::uint8_t boardId) noexcept
{
    switch (boardId) {
    case kBoardIdHermes:     return AnanModel::Anan100;
    case kBoardIdHermesII:   return AnanModel::Anan100B;
    case kBoardIdOrion:      return AnanModel::Anan200D;
    case kBoardIdOrion2:     return AnanModel::Anan7000DLE;
    case kBoardIdSaturn:
    case kBoardIdSaturnMkII: return AnanModel::AnanG2;
    case kBoardIdHermesC10:  return AnanModel::AnanG2E;
    case kBoardIdHermesLite: return AnanModel::HermesLite2;   // build 723
    default:                 return AnanModel::Anan100D;
    }
}

std::optional<AnanModel> modelFromKey(const char* key, std::size_t len) noexcept
{
    for (const ModelTraits& t : allTraits()) {
        if (std::strlen(t.key) == len && std::memcmp(t.key, key, len) == 0)
            return t.model;
    }
    return std::nullopt;
}

double couplerWatts(const CouplerCal& cal, int raw, bool sixMeters) noexcept
{
    const double v = std::max(0, raw - cal.adcOffset) / 4095.0 * cal.refVolts;
    const double bridge = sixMeters ? cal.bridgeVolts6m : cal.bridgeVolts;
    return bridge > 0.0 ? v * v / bridge : 0.0;
}

BoardProfile defaultBoardProfile() noexcept
{
    return *boardProfileFor(kBoardIdAngelia);
}

std::array<std::uint8_t, 60> buildDiscovery() noexcept
{
    std::array<std::uint8_t, 60> pkt{};
    pkt[4] = 0x02;  // Discovery Command (spec p.42-43)
    return pkt;
}

std::optional<DiscoveryReply> parseDiscoveryReply(std::span<const std::uint8_t> data) noexcept
{
    // Bounds-check BEFORE indexing (Principle VII) -- this parses
    // unauthenticated UDP. 24 bytes covers the header through byte 23.
    if (data.size() < 24)
        return std::nullopt;
    if (data[0] != 0 || data[1] != 0 || data[2] != 0 || data[3] != 0)
        return std::nullopt;
    if (data[4] != 0x02 && data[4] != 0x03)
        return std::nullopt;

    DiscoveryReply r;
    r.streaming = data[4] == 0x03;
    for (std::size_t i = 0; i < r.mac.size(); ++i)
        r.mac[i] = data[5 + i];
    r.boardId = data[11];
    r.protoVersionRaw = data[12];
    r.firmwareVer = data[13];
    r.numDdc = data[20];
    r.freqIsPhaseWord = data[21] != 0;
    r.endianByteRaw = data[22];
    r.p2appBuild = data[23];
    return r;
}

std::vector<float> parseMicPacket(std::span<const std::uint8_t> bytes)
{
    std::vector<float> out;
    if (bytes.size() != kMicPacketBytes)
        return out;
    out.resize(kCodecFramesPerPacket);
    for (int i = 0; i < kCodecFramesPerPacket; ++i) {
        const auto s = static_cast<std::int16_t>(
            (static_cast<std::uint16_t>(bytes[4 + 2 * i]) << 8) | bytes[4 + 2 * i + 1]);
        out[static_cast<std::size_t>(i)] = static_cast<float>(s) / 32768.0f;
    }
    return out;
}

std::uint8_t cwModeControlByte(const CwKeyerOptions& k) noexcept
{
    if (!k.enabled)
        return 0x00;
    std::uint8_t b = 0x02;                        // bit 1: CW keyer on
    if (k.paddleSwap)        b |= 0x04;           // bit 2: reverse paddles
    if (k.mode >= 1)         b |= 0x08;           // bit 3: iambic (else straight key)
    if (k.sidetoneLevel > 0) b |= 0x10;           // bit 4: sidetone
    if (k.mode == 2)         b |= 0x20;           // bit 5: mode B
    if (k.strictSpacing)     b |= 0x40;           // bit 6: strict character spacing
    if (k.breakIn)           b |= 0x80;           // bit 7: break-in
    return b;
}

std::array<std::uint8_t, 60> buildTransmitSpecific(std::uint32_t seq, bool micBoost,
                                                   const CwKeyerOptions& cw,
                                                   int txAttenuationDb,
                                                   int psFeedbackAttDb,
                                                   int psFeedbackAdc,
                                                   std::uint8_t micControlBits,
                                                   int adc1TxAttenuationDb,
                                                   int adc0TxAttenuationDb) noexcept
{
    std::array<std::uint8_t, 60> pkt{};
    writeU32be(&pkt[0], seq);
    pkt[4] = 1;      // one DAC
    // 5..13, 17: the FPGA CW keyer (Thetis CmdTx layout).
    pkt[5] = cwModeControlByte(cw);
    if (cw.enabled) {
        const int st = std::clamp(cw.sidetoneHz, 100, 3000);
        const int hang = std::clamp(cw.hangMs, 0, 0xFFFF);
        // ANAN fork build 941 (operator, 1.12, from the users: "the CW
        // monitor level for the radio's codec rises from 0 to 50 % and falls
        // back to nothing from 50 to 100 %"). OUR ERROR: the slider's 0..255
        // went into byte 6 as it is, but the firmware takes the sidetone level
        // as 0..127 (Thetis sends 0..127 here, as Protocol 1 does -- there we
        // halve it, P2Transport::p1State): 128..255 read as a negative
        // amplitude falling back to 0. Halved here too.
        pkt[6] = static_cast<std::uint8_t>(std::clamp(cw.sidetoneLevel, 0, 255) / 2);
        pkt[7] = static_cast<std::uint8_t>((st >> 8) & 0xFF);
        pkt[8] = static_cast<std::uint8_t>(st & 0xFF);
        pkt[9] = static_cast<std::uint8_t>(std::clamp(cw.speedWpm, 1, 99));
        pkt[10] = static_cast<std::uint8_t>(std::clamp(cw.weight, 0, 100));
        pkt[11] = static_cast<std::uint8_t>((hang >> 8) & 0xFF);
        pkt[12] = static_cast<std::uint8_t>(hang & 0xFF);
    }
    // RF Delay: a transmitter setting (TX applet), sent in every mode.
    pkt[13] = static_cast<std::uint8_t>(std::clamp(cw.rfDelayMs, 0, 255));
    pkt[17] = static_cast<std::uint8_t>(std::clamp(cw.edgeMs, 0, 255));
    // 14..16: DUC rate / bits -- fixed 192 ksps / 24 bit on this hardware.
    // mic: no line-in (bit 0), boost +20 dB (bit 1) on request, mic PTT
    // ENABLED (bit 2 = 0).
    pkt[50] = static_cast<std::uint8_t>((micBoost ? 0x02 : 0x00) | (micControlBits & 0x3c));
    pkt[51] = 0;     // line-in gain
    // 57..59: step attenuator of ADC2 / ADC1 / ADC0 during transmit
    // (Thetis CmdTx, SetTxAttenData; default 31 there).
    const auto att = static_cast<std::uint8_t>(std::clamp(txAttenuationDb, 0, 31));
    pkt[57] = att;
    pkt[58] = adc1TxAttenuationDb >= 0
        ? static_cast<std::uint8_t>(std::clamp(adc1TxAttenuationDb, 0, 31)) : att;   // build 542
    pkt[59] = adc0TxAttenuationDb >= 0
        ? static_cast<std::uint8_t>(std::clamp(adc0TxAttenuationDb, 0, 31)) : att;   // build 561
    if (psFeedbackAttDb >= 0)
        pkt[psFeedbackAdc == 1 ? 58 : 59] = static_cast<std::uint8_t>(std::clamp(psFeedbackAttDb, 0, 31));
    return pkt;
}

std::array<std::uint8_t, 1444> buildDucIq(std::uint32_t seq,
                                          std::span<const std::complex<float>> iq) noexcept
{
    std::array<std::uint8_t, 1444> pkt{};
    writeU32be(&pkt[0], seq);
    const std::size_t n = std::min(iq.size(), static_cast<std::size_t>(kDucSamplesPerPacket));
    auto put24 = [](std::uint8_t* p, float v) {
        const float c = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
        const auto s = static_cast<std::int32_t>(std::lround(c * static_cast<float>(kFullScale24Bit)));
        p[0] = static_cast<std::uint8_t>((s >> 16) & 0xFF);
        p[1] = static_cast<std::uint8_t>((s >> 8) & 0xFF);
        p[2] = static_cast<std::uint8_t>(s & 0xFF);
    };
    for (std::size_t i = 0; i < n; ++i) {
        put24(&pkt[4 + 6 * i], iq[i].real());
        put24(&pkt[4 + 6 * i + 3], iq[i].imag());
    }
    return pkt;
}

std::array<std::uint8_t, 60> buildGeneral(std::uint8_t alexEnableMask, bool paEnable,
                                          const WidebandOptions& wideband,
                                          bool apolloAtu) noexcept
{
    std::array<std::uint8_t, 60> pkt{};
    // Bytes 40/41 stay 0: the RGMII delay control of the test firmware v4..v7
    // is gone in v8 (the delays are fixed in the firmware).
    pkt[58] = paEnable ? 0x01 : 0x00;   // bit[0] = PA enable (spec p.21)
    if (apolloAtu)   // build 962: bit[1] enables the Apollo automatic ATU (spec v4.4 p.23)
        pkt[58] |= 0x02;
    pkt[4] = 0x00;  // Command byte for the General Packet (spec p.19)
    // Bytes 5-22 (port table) left zero: "if set to zero the default port
    // will be used" (p.19-20). No renegotiation in Phase 1b.
    pkt[37] = 0x08; // bit[3]: DDC/DUC frequency as PHASE WORD (p.21) --
                     // matches Discovery byte 21 == 1, not a guess.
    pkt[38] = 0x01; // bit[0]: hardware reset timer / watchdog ON (p.8, p.21).
                     // See buildGeneral()'s header comment for why this stays
                     // on deliberately.
    pkt[39] = 0x00; // BE + 3-byte -- the only format Discovery byte22==0
                     // declares (p.22, p.45). See discoveryDeclaresBigEndian3Byte().
    pkt[59] = alexEnableMask; // bit[n] enables Alex board n (spec p.16, App. D)
    // Wideband (bytes 23..28); all zero while off, as before.
    if (wideband.enableMask != 0) {
        pkt[23] = wideband.enableMask;
        writeU16be(&pkt[24], static_cast<std::uint16_t>(kWidebandSamplesPerPacket));
        pkt[26] = 16;
        pkt[27] = wideband.updateMs;
        pkt[28] = wideband.packetsPerFrame;
    }
    return pkt;
}

bool parseWidebandPacket(std::span<const std::uint8_t> data, std::uint32_t& seq,
                         float* samples512) noexcept
{
    if (data.size() != static_cast<std::size_t>(kWidebandPacketBytes) || !samples512)
        return false;
    seq = readU32be(&data[0]);
    constexpr float kScale = 1.0f / 32768.0f;
    for (int i = 0; i < kWidebandSamplesPerPacket; ++i) {
        const auto hi = static_cast<std::uint16_t>(data[4 + 2 * i]);
        const auto lo = static_cast<std::uint16_t>(data[5 + 2 * i]);
        samples512[i] = static_cast<float>(static_cast<std::int16_t>((hi << 8) | lo)) * kScale;
    }
    return true;
}

std::array<std::uint8_t, 1444> buildDdcSpecific(std::span<const DdcConfig> ddcs, int numAdcs,
                                                bool ditherEnabled, bool randomEnabled,
                                                int hwDdcBase, const PsDdcOptions& ps,
                                                int hwDdcWrap) noexcept
{
    std::array<std::uint8_t, 1444> pkt{};  // full spec length (80 DDCs); unused DDCs
                                            // stay zero/disabled
    pkt[4] = static_cast<std::uint8_t>(numAdcs);  // "number of ADCs the hardware
                                                   // supports" (p.25)
    // Bytes 5/6: one Dither/Random control on this radio, not a per-ADC
    // pair, so both ADC0 and ADC1 bits track it together regardless of
    // which ADC any given DDC actually selects.
    pkt[5] = ditherEnabled ? 0x03 : 0x00;
    pkt[6] = randomEnabled ? 0x03 : 0x00;

    // Clamp rather than trust the caller: writing rows for more DDCs than
    // kMaxDdcs would keep landing inside this 1444-byte packet (the spec has
    // room for 80), so this is not a buffer guard -- it is a refusal to
    // enable hardware receivers the rest of this backend is not driving.
    const std::size_t count =
        std::min(ddcs.size(), static_cast<std::size_t>(kMaxDdcs));
    // Byte 7 holds the enable bits for DDC0..7; the base keeps every enabled
    // DDC inside it (rxDdcBase 2 + kMaxDdcs 4 = DDC5 at most).
    const std::size_t base = static_cast<std::size_t>(std::clamp(hwDdcBase, 0, 8 - kMaxDdcs));

    const std::size_t wrap = static_cast<std::size_t>(std::clamp(hwDdcWrap, 0, 8));
    std::uint8_t enableBits = 0;
    for (std::size_t n = 0; n < count; ++n) {
        const std::size_t hw = hwDdcFor(n, base, wrap);
        // Build 466: DDC0 / DDC1 are PureSignal's while it transmits (the rows
        // below); a receiver wrapped onto them waits.
        if (ps.active && hw < 2)
            continue;
        enableBits |= static_cast<std::uint8_t>(1u << hw);
        // One 6-byte row per DDC: ADC select, 2-byte rate, CIC1, CIC2,
        // sample size. Offsets confirmed against the single-DDC layout this
        // replaced (DDC0: 17 / 18-19 / 20-21 / 22), which is bench-proven.
        const std::size_t row = 17 + 6 * hw;
        pkt[row] = static_cast<std::uint8_t>(ddcs[n].adcIndex);
        writeU16be(&pkt[row + 1], static_cast<std::uint16_t>(ddcs[n].rateKsps));
        // row+3, row+4 = CIC1/CIC2, "For Future use" (p.25) -- left zero.
        pkt[row + 5] = 24;   // sample size, 24 bits (default, made explicit)
    }
    if (ps.active) {
        // DDC0 = feedback ADC, DDC1 = the TX DAC (ADC index numAdcs),
        // 192 ksps, 24 bit; DDC1 synchronised to DDC0; only DDC0 enabled.
        // feedbackAdc == numAdcs: DDC0 on the DAC too (firmware loopback test).
        pkt[17] = static_cast<std::uint8_t>(std::clamp(ps.feedbackAdc, 0, numAdcs));
        writeU16be(&pkt[18], static_cast<std::uint16_t>(kPsFeedbackRateKsps));
        pkt[22] = 24;
        pkt[23] = static_cast<std::uint8_t>(numAdcs);
        writeU16be(&pkt[24], static_cast<std::uint16_t>(kPsFeedbackRateKsps));
        pkt[28] = 24;
        pkt[1363] = 0x02;
        enableBits = static_cast<std::uint8_t>(enableBits | 0x01);
    }
    pkt[7] = enableBits;   // bit[n] enables hardware DDC n
    return pkt;
}

bool decodePsPairs(std::span<const std::uint8_t> data, std::vector<double>& tx,
                   std::vector<double>& rx) noexcept
{
    const auto frame = parseDdcFrame(data);
    if (!frame)
        return false;
    const std::size_t samples = frame->samples;
    const std::uint8_t* p = frame->iqRaw.data();
    constexpr double kScale = 1.0 / 8388608.0;
    auto s24 = [](const std::uint8_t* b) {
        std::int32_t v = (std::int32_t(b[0]) << 16) | (std::int32_t(b[1]) << 8) | std::int32_t(b[2]);
        if (v & 0x800000)
            v -= 0x1000000;
        return v;
    };
    for (std::size_t i = 0; i + 1 < samples; i += 2) {
        const std::uint8_t* d0 = p + 6 * i;        // DDC0: feedback
        const std::uint8_t* d1 = p + 6 * (i + 1);  // DDC1: TX DAC
        rx.push_back(s24(d0) * kScale);
        rx.push_back(s24(d0 + 3) * kScale);
        tx.push_back(s24(d1) * kScale);
        tx.push_back(s24(d1 + 3) * kScale);
    }
    return true;
}

std::array<std::uint8_t, 1444> buildDdcSpecific(int ddc0RateKsps, int numAdcs,
                                                bool ditherEnabled, bool randomEnabled,
                                                int ddc0AdcIndex) noexcept
{
    // Delegates so the row layout has exactly one implementation; the
    // single-DDC output stays byte-identical to what this function built
    // before the multi-DDC overload existed (pinned by the existing tests).
    const DdcConfig one{ddc0RateKsps, ddc0AdcIndex};
    return buildDdcSpecific(std::span<const DdcConfig>(&one, 1),
                            numAdcs, ditherEnabled, randomEnabled);
}

std::uint16_t alexRxFilterBits(AlexRxFilter filter) noexcept
{
    // Bits from the spec's SATURN/ANAN-G2 Alex0 and Alex1 tables (p.91). The
    // shift yields unsigned int; the casts narrow it to the 16-bit word.
    switch (filter) {
    case AlexRxFilter::Bypass:    return std::uint16_t(1u << 12);
    case AlexRxFilter::Bpf1_5MHz: return std::uint16_t(1u << 6);
    case AlexRxFilter::Bpf6_5MHz: return std::uint16_t(1u << 5);
    case AlexRxFilter::Bpf9_5MHz: return std::uint16_t(1u << 4);
    case AlexRxFilter::Bpf13MHz:  return std::uint16_t(1u << 1);
    case AlexRxFilter::Bpf20MHz:  return std::uint16_t(1u << 2);
    case AlexRxFilter::Preamp6m:  return std::uint16_t(1u << 3);
    }
    // Unreachable for a valid enumerator. Bypass, not zero: zero energises no
    // relay, and with the bank in series that is no signal path (p.90).
    return std::uint16_t(1u << 12);
}

AlexRxFilter legacyAlexHpfFor(double tunedHz) noexcept
{
    const double mhz = tunedHz / 1e6;
    if (!std::isfinite(mhz) || mhz < 1.8) {
        return AlexRxFilter::Bypass;
    }
    if (mhz < 6.5) {
        return AlexRxFilter::Bpf1_5MHz;   // bit 6: 1.5 MHz HPF
    }
    if (mhz < 9.5) {
        return AlexRxFilter::Bpf6_5MHz;   // bit 5: 6.5 MHz HPF
    }
    if (mhz < 13.0) {
        return AlexRxFilter::Bpf9_5MHz;   // bit 4: 9.5 MHz HPF
    }
    if (mhz < 20.0) {
        return AlexRxFilter::Bpf13MHz;    // bit 1: 13 MHz HPF
    }
    // ANAN-100D port (operator, 31.10): 6 m used to select bit 3, the "6M
    // Preamp", as its filter -- the LNA came on by itself on 6 m and the LNA
    // button could not turn it off. 6 m keeps a filter in circuit (the 20 MHz
    // HPF, the highest section, which passes 6 m) and the preamp is the LNA
    // button's alone (HighPriorityOptions::alexPreamp, the LNA bit).
    return AlexRxFilter::Bpf20MHz;        // bit 2: 20 MHz HPF (also 6 m)
}

std::uint32_t legacyAlexLpfBitsFor(double hz) noexcept
{
    constexpr std::uint32_t kLpf6Bypass = std::uint32_t{1} << 29;
    constexpr std::uint32_t kLpf12_10   = std::uint32_t{1} << 30;
    constexpr std::uint32_t kLpf17_15   = std::uint32_t{1} << 31;
    constexpr std::uint32_t kLpf30_20   = std::uint32_t{1} << 20;
    constexpr std::uint32_t kLpf60_40   = std::uint32_t{1} << 21;
    constexpr std::uint32_t kLpf80      = std::uint32_t{1} << 22;
    constexpr std::uint32_t kLpf160     = std::uint32_t{1} << 23;
    if (!std::isfinite(hz) || hz > 35'600'000.0) {
        return kLpf6Bypass;
    }
    if (hz > 24'000'000.0) {
        return kLpf12_10;
    }
    if (hz > 16'500'000.0) {
        return kLpf17_15;
    }
    if (hz > 8'000'000.0) {
        return kLpf30_20;
    }
    if (hz > 5'000'000.0) {
        return kLpf60_40;
    }
    if (hz > 2'500'000.0) {
        return kLpf80;
    }
    return kLpf160;
}

AlexRxFilter alexRxFilterFor(double tunedHz) noexcept
{
    const double mhz = tunedHz / 1e6;
    // Every comparison with NaN is false, so a non-finite frequency would fall
    // through to the 6 m preamp, which on HF is silence.
    if (!std::isfinite(mhz)) {
        return AlexRxFilter::Bypass;
    }
    if (mhz < 1.5) {
        return AlexRxFilter::Bypass;      // below the bank's lowest filter
    }
    if (mhz < 2.1) {
        return AlexRxFilter::Bpf1_5MHz;   // 160 m
    }
    if (mhz < 5.5) {
        return AlexRxFilter::Bpf6_5MHz;   // 80 m, 60 m
    }
    if (mhz < 11.0) {
        return AlexRxFilter::Bpf9_5MHz;   // 40 m, 30 m
    }
    if (mhz < 22.0) {
        return AlexRxFilter::Bpf13MHz;    // 20 m, 17 m, 15 m
    }
    if (mhz < 35.0) {
        return AlexRxFilter::Bpf20MHz;    // 12 m, 10 m
    }
    return AlexRxFilter::Preamp6m;        // 6 m
}

std::array<std::uint8_t, 1444> buildHighPriority(bool run,
                                                  std::span<const std::uint32_t> ddcFreqWords,
                                                  bool bypassAdc0Filters,
                                                  bool bypassAdc1Filters,
                                                  int adc0AttenuationDb,
                                                  int adc1AttenuationDb,
                                                  const HighPriorityOptions& opts) noexcept
{
    std::array<std::uint8_t, 1444> pkt{};  // full spec length
    pkt[4] = run ? 0x01 : 0x00;  // bit[0] = run
    // ANAN-100D port: PTT0 (bit 1), DUC0 phase word, drive level.
    if (run && opts.transmitting)
        pkt[4] |= 0x02;
    // Build 850: the PC's CW key lines (Thetis CmdHighPriority byte 5).
    if (run)
        pkt[5] = static_cast<std::uint8_t>(opts.cwxBits & 0x07);
    writeU32be(&pkt[329], opts.ducPhaseWord);
    pkt[345] = static_cast<std::uint8_t>(std::clamp(opts.driveLevel, 0, 255));
    // One 4-byte frequency/phase word per DDC at 9 + 4*n (p.32). Same
    // clamp-and-ignore contract as buildDdcSpecific().
    const std::size_t count =
        std::min(ddcFreqWords.size(), static_cast<std::size_t>(kMaxDdcs));
    const std::size_t base =
        static_cast<std::size_t>(std::clamp(opts.hwDdcBase, 0, 8 - kMaxDdcs));
    const std::size_t wrap = static_cast<std::size_t>(std::clamp(opts.hwDdcWrap, 0, 8));
    std::uint8_t occupied = 0;   // build 466: the hardware DDCs that carry a receiver
    for (std::size_t n = 0; n < count; ++n) {
        const std::size_t hw = hwDdcFor(n, base, wrap);
        occupied = static_cast<std::uint8_t>(occupied | (1u << hw));
        writeU32be(&pkt[9 + 4 * hw], ddcFreqWords[n]);
    }
    if (opts.mirrorRxWordsBelowBase && count > 0) {
        for (std::size_t n = 0; n < base; ++n) {
            if (!(occupied & (1u << n)))
                writeU32be(&pkt[9 + 4 * n], ddcFreqWords[std::min(n, count - 1)]);
        }
    }
    // PureSignal while transmitting: DDC0 and DDC1 on the transmit frequency.
    if (run && opts.transmitting && opts.psEnabled) {
        writeU32be(&pkt[9], opts.ducPhaseWord);
        writeU32be(&pkt[13], opts.ducPhaseWord);
    }

    const bool coupler = opts.psEnabled || opts.psCouplerOnTx;   // build 502
    if (opts.alexScheme == AlexScheme::LegacyHighPassLowPass) {
        // ANAN-100/100D/200D (deskHPSDR new_protocol.c, default case; alex.h).
        // Alex0 = the receive state: ANT1 (bit 24), the ADC0 high-pass
        // selection, and the TX low-pass filter the Ant1/2/3 receive path
        // runs through. A bypassed ADC0 also takes the widest LPF.
        std::uint32_t alex0 = 0;
        bool adc0Bypassed = false;
        if (opts.adc0Filter) {
            alex0 |= alexRxFilterBits(*opts.adc0Filter);
            adc0Bypassed = *opts.adc0Filter == AlexRxFilter::Bypass;
        } else if (bypassAdc0Filters) {
            alex0 |= std::uint32_t{1} << 12;
            adc0Bypassed = true;
        }
        const std::uint32_t lpf = adc0Bypassed
            ? legacyAlexLpfBitsFor(std::numeric_limits<double>::infinity())
            : legacyAlexLpfBitsFor(opts.rxLpfFrequencyHz);
        // The transmit LPF follows the TX frequency (the PA's harmonic filter:
        // never the receive one while transmitting).
        const double txHz = opts.txFrequencyHz > 0.0 ? opts.txFrequencyHz
                                                     : opts.rxLpfFrequencyHz;
        const std::uint32_t txLpf = legacyAlexLpfBitsFor(txHz);
        const std::uint32_t relay = opts.paEnabled ? kAlexTxRelay : 0u;
        const std::uint32_t txAnt = legacyAlexAntennaBit(opts.txAntenna);
        if (run && opts.transmitting) {
            alex0 |= txAnt | txLpf | relay;
            // Build 502: the coupler path (PS bit and the feedback input)
            // with PureSignal on, or on every transmission when the operator
            // asked for it ("PS Coupler Always when TX"; build 438 did the
            // input unconditionally).
            // Build 505: the PS bit is PureSignal's alone again (as before
            // 502); the option switches the feedback input only.
            if (opts.psEnabled)
                alex0 |= kAlexPsBit;
            if (coupler && opts.psFeedbackSource == 1)
                alex0 |= kAlexRxExt1 | kAlexRxBypass;   // EXT1 (old PA board)
            else if (coupler && opts.psFeedbackSource == 2)
                alex0 |= kAlexRxBypass;                 // RX bypass input
        } else
            alex0 |= legacyAlexAntennaBit(opts.rxAntenna) | lpf
                     | (opts.alexPreamp ? std::uint32_t{1} << 3 : 0u);
        writeU32be(&pkt[1432], alex0);
        // Alex1 = the TX state ("Jan 2023 protocol update", new_protocol.c):
        // TX antenna, the LPF for the transmit frequency, the T/R relay.
        writeU32be(&pkt[1428], txAnt | txLpf | relay | (opts.psEnabled ? kAlexPsBit : 0u));
        // No ADC1 filter bank, so bypassAdc1Filters/adc1Filter have nothing
        // to drive; no speaker amplifier mute bit on these boards.
        if (opts.muteSpeakerAmp && opts.boardHasSpeakerAmpMute) {
            pkt[1400] = std::uint8_t(1u << 1);
        }
        if (opts.tunerStart)
            pkt[1400] |= std::uint8_t(1u << 2);
        if (opts.xvtrEnable)   // build 637
            pkt[1400] |= std::uint8_t(1u << 0);
        if (opts.clientTune)   // build 962: ClientControl [0] = TUNE (spec v4.4)
            pkt[1397] = 0x01;
        // User Out / open collectors (spec p.27, Thetis network.c).
        pkt[1401] = std::uint8_t((opts.openCollector << 1) & 0xfe);
        pkt[1443] = static_cast<std::uint8_t>(
            std::clamp(adc0AttenuationDb, 0, kMaxStepAttenuationDb));
        pkt[1442] = static_cast<std::uint8_t>(
            std::clamp(adc1AttenuationDb, 0, kMaxStepAttenuationDb));
        return pkt;
    }

    if (opts.alexScheme == AlexScheme::Orion2BandPass) {
        // ANAN-7000DLE/8000DLE/G2/G2-1K/G2E (deskHPSDR new_protocol.c,
        // NEW_DEVICE_ORION2/SATURN/G2E; alex.h ALEX_ANAN7000_*).
        std::uint32_t alex0 = 0;
        std::uint32_t alex1 = 0;
        const bool tx = run && opts.transmitting;
        if (opts.paEnabled) {
            if (tx)
                alex0 |= kAlexTxRelay;
            alex1 |= kAlexTxRelay;
        }
        if (opts.psEnabled) {   // build 505: PureSignal only, as before 502
            if (tx)
                alex0 |= kAlexPsBit;
            alex1 |= kAlexPsBit;
        }
        // ADC0 and ADC1 band-pass banks (the series bank: one relay, never 0).
        if (opts.adc0Filter)
            alex0 |= alexRxFilterBits(*opts.adc0Filter);
        else
            alex0 |= std::uint32_t{1} << 12;
        if (opts.boardHasAdc1FilterBank) {
            if (opts.adc1Filter)
                alex1 |= alexRxFilterBits(*opts.adc1Filter);
            else
                alex1 |= std::uint32_t{1} << 12;
            // ADC1 grounded while transmitting, unless it is the PS feedback.
            if (tx && opts.adc1GroundOnTx && !(opts.psEnabled && opts.psFeedbackOnAdc1))
                alex1 |= std::uint32_t{1} << 8;
        }
        (void)bypassAdc0Filters;
        (void)bypassAdc1Filters;
        // The TX low-pass bank follows the transmit frequency only: on these
        // boards the receive path does not run through it.
        const double txHz = opts.txFrequencyHz > 0.0 ? opts.txFrequencyHz
                                                     : opts.rxLpfFrequencyHz;
        const std::uint32_t txLpf = legacyAlexLpfBitsFor(txHz);
        alex0 |= txLpf;
        alex1 |= txLpf;
        // PureSignal feedback while transmitting, as Thetis on the ORION MkII
        // boards (setup.cs: "Ext 1 on Tx" / "Rx BYPASS on Tx" = Alex.cs
        // Ext1OutOnTx / Ext2OutOnTx -> SetAntBits): internal coupler = no RX
        // input bit; EXT1 = _Rx_2_In + _Rx_1_Out; RX bypass = _Rx_1_In +
        // _Rx_1_Out. Build 427: OUR ERROR -- both sent only _Rx_1_Out, so the
        // input relay never switched to the chosen feedback port.
        // Build 438: PS on or off (duplex monitoring of the own signal).
        // Build 502: with PS off only when "PS Coupler Always when TX" is on.
        if (tx && coupler && opts.psFeedbackSource != 0)
            alex0 |= kAlexRxBypass | (opts.psFeedbackSource == 1 ? kAlexRxExt1 : kAlexRxExt2);
        // Antennas: Alex0 the receive antenna (the TX one while transmitting),
        // Alex1 always the TX antenna.
        alex0 |= legacyAlexAntennaBit(tx ? opts.txAntenna : opts.rxAntenna);
        alex1 |= legacyAlexAntennaBit(opts.txAntenna);
        writeU32be(&pkt[1432], alex0);
        writeU32be(&pkt[1428], alex1);
        if (opts.muteSpeakerAmp && opts.boardHasSpeakerAmpMute)
            pkt[1400] = std::uint8_t(1u << 1);
        if (opts.tunerStart)
            pkt[1400] |= std::uint8_t(1u << 2);
        if (opts.xvtrEnable)   // build 637
            pkt[1400] |= std::uint8_t(1u << 0);
        if (opts.clientTune)   // build 962: ClientControl [0] = TUNE (spec v4.4)
            pkt[1397] = 0x01;
        pkt[1401] = std::uint8_t((opts.openCollector << 1) & 0xfe);
        pkt[1443] = static_cast<std::uint8_t>(
            std::clamp(adc0AttenuationDb, 0, kMaxStepAttenuationDb));
        pkt[1442] = static_cast<std::uint8_t>(
            std::clamp(adc1AttenuationDb, 0, kMaxStepAttenuationDb));
        return pkt;
    }

    // Alex0, bytes 1432-1435: ANT1 (bit 24) in the TX/antenna half, ADC0's
    // receive selection in the low half. A filter replaces bypass: the series
    // bank takes one relay. See this function's declaration comment.
    std::uint32_t alex0 = std::uint32_t{1} << 24;
    if (opts.adc0Filter) {
        alex0 |= alexRxFilterBits(*opts.adc0Filter);
    } else if (bypassAdc0Filters) {
        alex0 |= std::uint32_t{1} << 12;
    }
    writeU32be(&pkt[1432], alex0);
    // Alex1 (RX2/BPF2), bytes 1430-1431: ADC1's receive word, the same bits
    // (p.91's Alex1 table).
    if (opts.adc1Filter) {
        writeU16be(&pkt[1430], alexRxFilterBits(*opts.adc1Filter));
    } else if (bypassAdc1Filters) {
        writeU16be(&pkt[1430], std::uint16_t{1} << 12);
    }
    // Byte 1400 bit 1 mutes the speaker amplifier; bits 0 and 2 stay clear
    // (HighPriorityOptions::muteSpeakerAmp).
    if (opts.muteSpeakerAmp) {
        pkt[1400] = std::uint8_t(1u << 1);
    }
    if (opts.tunerStart)
        pkt[1400] |= std::uint8_t(1u << 2);
    if (opts.xvtrEnable)   // build 637
        pkt[1400] |= std::uint8_t(1u << 0);
    if (opts.clientTune)   // build 962: ClientControl [0] = TUNE (spec v4.4)
        pkt[1397] = 0x01;
    pkt[1401] = std::uint8_t((opts.openCollector << 1) & 0xfe);
    // Step attenuators, pp.34,36: byte 1443 = ADC0, byte 1442 = ADC1, 0-31 dB.
    pkt[1443] = static_cast<std::uint8_t>(
        std::clamp(adc0AttenuationDb, 0, kMaxStepAttenuationDb));
    pkt[1442] = static_cast<std::uint8_t>(
        std::clamp(adc1AttenuationDb, 0, kMaxStepAttenuationDb));
    return pkt;
}

std::array<std::uint8_t, 1444> buildHighPriority(bool run, std::uint32_t ddc0FreqWord,
                                                  bool bypassAdc0Filters,
                                                  bool bypassAdc1Filters,
                                                  int adc0AttenuationDb,
                                                  int adc1AttenuationDb,
                                                  const HighPriorityOptions& opts) noexcept
{
    // Delegates, same reasoning as buildDdcSpecific()'s single-DDC overload:
    // one implementation of the row layout, and byte-identical output to
    // what this built before (pinned by the existing tests).
    return buildHighPriority(run, std::span<const std::uint32_t>(&ddc0FreqWord, 1),
                             bypassAdc0Filters, bypassAdc1Filters,
                             adc0AttenuationDb, adc1AttenuationDb, opts);
}

std::array<std::uint8_t, kSpeakerPacketBytes> buildSpeakerAudio(
    std::uint32_t sequence, std::span<const std::int16_t> interleavedLr) noexcept
{
    std::array<std::uint8_t, kSpeakerPacketBytes> pkt{};
    writeU32be(pkt.data(), sequence);
    // Zero-initialised above, so the short-input case needs no separate fill
    // path -- everything past `count` is already silence. See the header for why
    // silence is the right answer here and a refusal is not.
    constexpr std::size_t kMaxSamples = kSpeakerSampleBytes / sizeof(std::int16_t);
    const std::size_t count = std::min(interleavedLr.size(), kMaxSamples);
    for (std::size_t i = 0; i < count; ++i) {
        // Reinterpreted through the unsigned type, not shifted as signed: a
        // right shift of a negative value is implementation-defined, and every
        // sample below -1 dBFS is negative half the time. The two's-complement
        // bit pattern is what the wire wants and what the cast produces.
        writeU16be(pkt.data() + 4 + i * sizeof(std::int16_t),
                   static_cast<std::uint16_t>(interleavedLr[i]));
    }
    return pkt;
}

std::optional<HighPriorityStatus> parseHighPriorityStatus(
    std::span<const std::uint8_t> data) noexcept
{
    if (data.size() != kHighPriorityStatusBytes)
        return std::nullopt;
    HighPriorityStatus s;
    s.seq = readU32be(data.data());
    s.speakerUnderflow = (data[30] & 0b0000'1000) != 0;
    s.speakerFifoLevel = readU16be(data.data() + 37);
    // In bounds by the exact-size guard above, which admits only 60 bytes.
    s.supplyRailCounts = readU16be(data.data() + 57);
    return s;
}

std::optional<int> ddcIndexForSenderPort(std::uint16_t senderPort, int numDdc,
                                          std::uint16_t basePort) noexcept
{
    if (numDdc <= 0 || senderPort < basePort)
        return std::nullopt;
    // Widened to int before subtracting: both operands are uint16_t, and the
    // guard above already rules out the wrap case, but doing the arithmetic
    // in int keeps that correctness local rather than resting on the guard.
    const int index = static_cast<int>(senderPort) - static_cast<int>(basePort);
    if (index >= numDdc)
        return std::nullopt;
    return index;
}

std::optional<DdcFrame> parseDdcFrame(std::span<const std::uint8_t> data) noexcept
{
    // Bounds-check BEFORE indexing (Principle VII) -- the declared sample
    // count is used to REJECT a malformed/foreign datagram below, never to
    // index past what the buffer actually contains.
    if (data.size() < static_cast<std::size_t>(kDdcHeaderLen))
        return std::nullopt;

    const std::uint32_t seq = readU32be(&data[0]);
    // bytes 4-11 (timestamp) are unused in Phase 1b -- header field only, p.54
    const std::uint16_t bitsPerSample = readU16be(&data[12]);
    const std::uint16_t samplesDeclared = readU16be(&data[14]);

    // STRICT shape check, not a clamp -- see this function's declaration
    // comment in P2Protocol.h for why.
    const std::size_t expectedLen = static_cast<std::size_t>(kDdcHeaderLen)
        + static_cast<std::size_t>(samplesDeclared) * static_cast<std::size_t>(kDdcSampleBytes);
    if (bitsPerSample != 24 || data.size() != expectedLen)
        return std::nullopt;

    DdcFrame frame;
    frame.seq = seq;
    frame.samples = samplesDeclared;
    frame.iqRaw = data.subspan(static_cast<std::size_t>(kDdcHeaderLen),
                               data.size() - static_cast<std::size_t>(kDdcHeaderLen));
    return frame;
}

std::complex<float> decodeIqSample(const std::uint8_t* be6) noexcept
{
    const int iRaw = (static_cast<std::int32_t>(be6[0]) << 16)
                    | (static_cast<std::int32_t>(be6[1]) << 8)
                    |  static_cast<std::int32_t>(be6[2]);
    const int qRaw = (static_cast<std::int32_t>(be6[3]) << 16)
                    | (static_cast<std::int32_t>(be6[4]) << 8)
                    |  static_cast<std::int32_t>(be6[5]);
    const float scale = 1.0f / static_cast<float>(kFullScale24Bit);
    return {static_cast<float>(signExtend24(iRaw)) * scale,
            static_cast<float>(signExtend24(qRaw)) * scale};
}

void decodeIq(const DdcFrame& frame, std::vector<std::complex<float>>& out)
{
    out.reserve(out.size() + static_cast<std::size_t>(frame.samples));
    for (int i = 0; i < frame.samples; ++i)
        out.push_back(decodeIqSample(&frame.iqRaw[static_cast<std::size_t>(i) * kDdcSampleBytes]));
}

}  // namespace AetherSDR::anan
