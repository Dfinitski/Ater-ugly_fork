#pragma once

// ANAN port (build 194): openHPSDR Protocol 1 (the "old" / USB-over-UDP
// protocol) for the same ANAN boards with Protocol 1 firmware.
//
// The framing is the HL2's (hl2/MetisProtocol.h: discovery, start/stop, EP2
// packets, EP6 decode -- the same protocol). What is ANAN-specific is here,
// taken from Thetis (ChannelMaster/networkproto1.c, netInterface.c and
// console.cs UpdateDDCs):
//   - the 17 C&C registers the host sends in rotation (WriteMainLoop),
//   - the DDC plan per board (nddc, which DDC is RX1 / RX2),
//   - the telemetry the radio returns in the EP6 C&C bytes.
// P2Transport keeps one radio state for both protocols; only the wire differs
// (P2Transport.cpp, "Protocol 1").
//
// Socket- and Qt-free.

#include "core/backends/anan/P2Protocol.h"
#include "core/backends/hl2/MetisProtocol.h"

#include <array>
#include <complex>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace AetherSDR::anan {

// Discovery reply byte 10 (Protocol 1 board type). Not the Protocol 2 ids.
inline constexpr std::uint8_t kP1BoardMetis = 0;
inline constexpr std::uint8_t kP1BoardHermes = 1;      // ANAN-10 / ANAN-100 (also 10E / 100B)
inline constexpr std::uint8_t kP1BoardGriffin = 2;
inline constexpr std::uint8_t kP1BoardAngelia = 4;     // ANAN-100D
inline constexpr std::uint8_t kP1BoardOrion = 5;       // ANAN-200D
inline constexpr std::uint8_t kP1BoardHermesLite = 6;  // HL2 (build 723: its own C&C rotation)
inline constexpr std::uint8_t kP1BoardOrion2 = 10;     // ANAN-7000DLE / 8000DLE / Orion MkII

// The Protocol 2 board id (P2Protocol.h) of a Protocol 1 board, for the board
// profile and the model list; nullopt for a board this backend does not drive.
[[nodiscard]] std::optional<std::uint8_t> p2BoardIdForP1(std::uint8_t p1Board) noexcept;
// Build 727: the same from a whole discovery reply. Board 6 is a Hermes-Lite 2
// only with gateware 40 or later (deskHPSDR old_discovery.c; Quisk ChangeLNA):
// a Hermes-Lite 1 (up to 31) has another LNA register and is not driven.
[[nodiscard]] std::optional<std::uint8_t> p2BoardIdForP1(std::uint8_t p1Board,
                                                         std::uint8_t gateware) noexcept;
// Build 727: the N2ADR IO board's one-byte frequency code (Quisk IOBoard.
// hertz2code): 0.5 + 15.47 ln(f / 18748.1), 1..255; 0 for 0 Hz.
[[nodiscard]] std::uint8_t hl2IoBoardFreqCode(double hz) noexcept;

// Thetis UpdateDDCs (console.cs), Protocol 1: how many DDCs the radio runs
// and which carry the receivers.
//   ANGELIA / ORION / ORION MkII: nddc 5 -- RX1 = DDC0 (DDC1 its diversity /
//     sync partner), RX2 = DDC2, DDC3 / DDC4 the PureSignal pair.
//   HERMES (ANAN-10 / 100): nddc 4 -- RX1 = DDC0, RX2 = DDC1, DDC2 / DDC3 PS.
//   HERMES II (ANAN-10E / 100B): nddc 2 -- RX1 = DDC0, RX2 = DDC1.
// ANAN fork build 468 (operator, 16.11): RX3 / RX4 as well. ANGELIA / ORION /
// ORION MkII: RX3 = DDC1 (diversity is not used), RX4 = DDC3 -- the PureSignal
// feedback DDC, PureSignal's while it transmits (P2Transport::updateHeldMask).
// HERMES: RX3 / RX4 = DDC2 / DDC3 (no PureSignal on these boards here).
// HERMES II: two DDCs, two receivers.
struct P1DdcPlan {
    int nddc = 5;
    std::array<int, 4> rxDdc{{0, 2, 1, 3}};
    int maxRx = 4;
    // The PureSignal pair (feedback, TX DAC reference); -1 = none.
    int psFbDdc = 3;
};
[[nodiscard]] P1DdcPlan p1DdcPlanFor(std::uint8_t p2BoardId) noexcept;

// Everything the C&C rotation carries (Thetis prn / prbpfilter fields).
struct P1CcState {
    bool mox = false;
    int rateCode = 0;                      // 0..3 = 48/96/192/384 ksps, all DDCs
    int nddc = 5;
    std::array<std::uint32_t, 7> ddcHz{};  // DDC0..DDC6 NCO frequency, Hz
    std::uint32_t txHz = 0;
    std::uint8_t openCollector = 0;        // 7 bits (OC1..OC7)
    bool dither = false;
    bool random = false;
    int antenna = 0;                       // 0..2 = ANT1..ANT3 (the TX one while MOX)
    bool duplex = true;
    // C0 0x00 C3 bits 5-7: the Alex RX-only input (0x20 EXT2, 0x40 EXT1,
    // 0x60 XVTR) and the RX bypass out (0x80). Build 213: used only for the
    // PureSignal feedback while transmitting, as on Protocol 2.
    std::uint8_t rxInputBits = 0;
    // 2 bits per DDC (DDC0 in bits 0-1): the ADC feeding it (Thetis
    // SetADC_cntrl_P1, "66554433221100").
    std::uint16_t adcControl = 0;
    int txAdc0AttDb = 0;                   // C0 0x1C C3: ADC0 attenuation while transmitting
    int driveLevel = 0;                    // 0..255
    bool micBoost = false;
    bool lineIn = false;
    // Alex, Protocol 1 bit order (Thetis SetAlexHPFBits / SetAlexLPFBits):
    // HPF 0x01 13 MHz, 0x02 20 MHz, 0x04 9.5 MHz, 0x08 6.5 MHz, 0x10 1.5 MHz,
    // 0x20 bypass, 0x40 6 m preamp; LPF 0x01 30/20, 0x02 60/40, 0x04 80,
    // 0x08 160, 0x10 6, 0x20 12/10, 0x40 17/15.
    std::uint8_t alexHpf = 0x20;
    std::uint8_t alexLpf = 0x10;
    std::uint8_t alex2Hpf = 0;             // ORION MkII: the ADC1 band-pass bank (C0 0x24)
    bool rx2GroundOnTx = false;
    bool paEnabled = false;
    // ANAN fork build 961: C0 0x12 C2 bit 3 (Thetis EnableApolloTuner, 0x08)
    // and bit 4 (EnableApolloAutoTune, 0x10), both while the operator's TUNE
    // is on (the operator: "the tuner always on while Tune is pressed").
    bool apolloTune = false;
    bool xvtrEnable = false;               // C0 0x24 C2 bit 0 (build 637, Thetis xvtr_enable)
    std::uint8_t micControl = 0;           // C0 0x14 C1 bits 4-6: TRS, bias, PTT
    int lineInGain = 0;
    bool pureSignal = false;               // C0 0x14 C2 bit 6
    // Build 504: C0 0x24 C2 bit 6, the internal coupler's relay on the ORION
    // MkII filter board (Thetis sends puresignal_run there too).
    bool psCouplerRelay = false;
    std::array<int, 3> rxAttDb{};          // step attenuator ADC0..ADC2, 0..31 dB
    // C0 0x16 C1 while transmitting: 31 dB as Thetis, the PureSignal
    // attenuator when ADC1 carries the feedback (build 430).
    int txAdc1AttDb = 31;
    // CW keyer (C0 0x16 / 0x1E / 0x20).
    bool cwKeyer = false;
    bool cwPaddleSwap = false;
    int cwMode = 2;                        // 0 straight, 1 iambic A, 2 iambic B
    int cwSpeedWpm = 20;
    int cwWeight = 50;
    bool cwStrictSpacing = false;
    int cwSidetoneLevel = 0;
    int cwRfDelayMs = 0;
    int cwHangMs = 250;
    int cwSidetoneHz = 700;
    // ---- ANAN fork build 723: Hermes-Lite 2 (MI0BOT's Thetis,
    // networkproto1.c WriteMainLoop_HL2; the HL2 gateware notes in
    // hl2/MetisProtocol.h) ----
    bool hermesLite = false;
    // AD9866 LNA gain, -12..+48 dB: C0 0x14 C4 = 0x40 | (gain + 12), the
    // receive value; the transmit one in C0 0x1C C3 = 0xC0 | (gain + 12),
    // which the gateware switches to by itself while transmitting (Quisk
    // ChangeTxLNA, "LNA during Tx", default -12 dB).
    int hl2RxGainDb = 20;
    int hl2TxGainDb = 20;
    // C0 0x2E (addr 0x17): PTT hang (C3, 5 bits, ms) and TX buffer latency
    // (C4, 7 bits, ms). Build 724: deskHPSDR's 20 / 40 ms (MI0BOT's Thetis:
    // 12 / 20; deskHPSDR measured the HL2's TX FIFO at ~75 ms and keeps 40).
    int hl2PttHangMs = 20;
    int hl2TxLatencyMs = 40;
    // C0 0x74 (addr 0x3A) C4: the radio resets when the host disconnects.
    bool hl2ResetOnDisconnect = false;
    // Build 726, Quisk (hermes/quisk_hardware.py, the HL2 settings):
    //   0x00[11] (C3 bit 3): the PWM output as band indicator (else fan
    //     speed); on an AK4951 board the loudspeaker on -- hl2Bit11;
    //   0x00[12] (C3 bit 4): power supply sync disabled;
    //   0x09[18] (C2 bit 2): T/R relay held in receive when the PA is off;
    //   0x09[20] (C2 bit 4): the AH-4 tune request.
    bool hl2Bit11 = false;
    bool hl2DisableSync = false;
    bool hl2LowPwrTrDisable = false;
    bool hl2AtuTune = false;
};

// ANAN fork build 725: the Hermes-Lite 2's drive. Its gateware takes only the
// top four bits of the drive byte -- 16 steps of 0.5 dB, -7.5..0 dB -- so the
// fine part is a scale on the transmit I/Q (deskHPSDR radio.c
// radio_calc_drive_level, its table verbatim): `level` 0..255 as for any
// board, `hwLevel` the byte sent (0, 16, .. 240), `iqScale` 0..1.
struct Hl2DriveSplit {
    int hwLevel = 0;
    double iqScale = 0.0;
};
[[nodiscard]] Hl2DriveSplit hl2DriveSplit(int level) noexcept;

// Number of C&C registers in the rotation (Thetis cases 0..16).
inline constexpr int kP1CcCount = 17;
// Build 723: the Hermes-Lite 2's rotation, cases 0..18 (WriteMainLoop_HL2:
// the 17 above plus addr 0x17 and 0x3A).
inline constexpr int kP1CcCountHl2 = 19;
[[nodiscard]] inline int p1CcCount(const P1CcState& s) noexcept
{
    return s.hermesLite ? kP1CcCountHl2 : kP1CcCount;
}

// The C&C bank `index` (0..16; 0..18 on a Hermes-Lite 2) for `s` (Thetis
// WriteMainLoop / WriteMainLoop_HL2). C0 bit 0 = MOX.
[[nodiscard]] hl2::Cc p1Cc(int index, const P1CcState& s) noexcept;

// The Alex HPF byte (Protocol 1 order) for a receive filter selection.
[[nodiscard]] std::uint8_t p1AlexHpfBits(AlexRxFilter f) noexcept;
// The Alex LPF byte (Protocol 1 order) for a frequency (deskHPSDR edges, as
// legacyAlexLpfBitsFor()).
[[nodiscard]] std::uint8_t p1AlexLpfBitsFor(double hz) noexcept;

// What one EP6 frame's C&C bytes report (Thetis MetisReadThreadMainLoop).
struct P1Status {
    bool ptt = false;
    bool dash = false;
    bool dot = false;
    int address = 0;                      // C0 bits 3-7
    // Set only for the address that carries them.
    std::optional<int> exciterRaw, fwdRaw, revRaw, userAdc0Raw, userAdc1Raw, supplyRaw;
    unsigned overloadBits = 0;            // bit n = ADCn clipping in this frame
    std::optional<int> firmwareVersion;   // address 0, C4
};
// `frame` points at a 512-byte EP6 frame (7F 7F 7F C0..C4 ...).
[[nodiscard]] std::optional<P1Status> parseP1Status(const std::uint8_t* frame) noexcept;

// Microphone samples (48 kHz, [-1, 1)) in an EP6 packet: the 2-byte word that
// closes each round, one in `decimation` rounds (rate / 48 kHz). `phase`
// carries the decimation across packets. Appends to `out`; returns the count.
int p1MicSamples(std::span<const std::uint8_t> pkt, int nddc, int decimation, int& phase,
                 std::vector<float>& out) noexcept;

// Which protocol a radio answered discovery with, by its IPv4 address
// (host order): the discovery sweep and the transport's own probe record it,
// so the backend knows before a session that a radio is Protocol 1 (its DDCs
// stop at 384 ksps). Thread-safe.
void noteProtocol1Host(std::uint32_t ipv4, bool protocol1);
[[nodiscard]] bool isProtocol1Host(std::uint32_t ipv4);
// Build 212: what the discovery sweep learned about a Protocol 1 host --
// its board (the Protocol 2 id) and gateware. Some Protocol 1 firmware
// answers discovery only when it is broadcast, so the transport's own
// unicast request can go unanswered; the transport then starts Protocol 1
// from this, as Thetis does (it never sends a unicast discovery).
struct Protocol1HostInfo {
    std::uint8_t boardId = 0;     // Protocol 2 board id (p2BoardIdForP1)
    std::uint8_t gateware = 0;
    bool redPitaya = false;       // build 906, isRedPitayaMac()
};
// ANAN fork build 906 (a user with a Red Pitaya, Protocol 1: "macros key the
// transmitter, but no Morse goes out"). Pavel Demin's HPSDR-compatible Red
// Pitaya server (red-pitaya-notes, sdr-transceiver-hpsdr.c) keys its CW keyer
// only from its own GPIO pins (cw_input() reads gpio_in) and passes the TX I/Q
// words straight to the DAC: the PC's key bits in those words (CWX / Dot /
// Dash, Thetis networkproto1.c) do nothing there. Its Ethernet MAC carries the
// Red Pitaya OUI 00:26:32 (Instrumentation Technologies; Red Pitaya FAQ).
[[nodiscard]] inline bool isRedPitayaMac(const std::array<std::uint8_t, 6>& mac) noexcept
{
    return mac[0] == 0x00 && mac[1] == 0x26 && mac[2] == 0x32;
}
void noteProtocol1Host(std::uint32_t ipv4, const Protocol1HostInfo& info);
[[nodiscard]] std::optional<Protocol1HostInfo> protocol1HostInfo(std::uint32_t ipv4);
// Build 221: the local IPv4 address (host order) the radio's discovery reply
// came in on (AnanRoute.h); the transport binds to it when the wildcard
// socket gets nothing back. Thread-safe.
void noteHostRoute(std::uint32_t radioIpv4, std::uint32_t localIpv4);
[[nodiscard]] std::optional<std::uint32_t> hostRoute(std::uint32_t radioIpv4);

// Transmit I/Q (build 197). The modulator (Hl2TxDsp) and the whole TX path
// run at the Protocol 2 DUC rate, 192 ksps; Protocol 1 carries TX I/Q at
// 48 ksps in the EP2 packets. 4:1 decimation, a 96-tap windowed-sinc low-pass
// (Blackman, cut-off 20 kHz: flat over any TX passband, -70 dB from 28 kHz),
// unity gain at DC. State carries across calls; reset() at the start of an over.
class P1TxDecimator {
public:
    static constexpr int kFactor = 4;
    static constexpr int kTaps = 96;
    P1TxDecimator();
    void reset() noexcept;
    // `in` holds n samples (n a multiple of 4); writes n / 4 to `out`.
    void process(const std::complex<float>* in, int n, std::complex<float>* out) noexcept;

private:
    std::array<float, kTaps> m_h{};
    std::array<std::complex<float>, 2 * kTaps> m_hist{};   // doubled ring: contiguous windows
    int m_pos = 0;
};

// PureSignal feedback (build 213). WDSP's calcc runs at 192 ksps, as the
// Protocol 2 PS DDC pair does; Protocol 1 streams all DDCs at the session
// rate. Both PS streams (feedback and TX reference) go through one instance
// each of this converter to 192 ksps: x4 at 48, x2 at 96, x1 at 192 and /2
// at 384 ksps. Identical filter and delay on both streams, so whatever it does
// to the signal cancels in calcc's comparison of the two. Windowed-sinc
// (Blackman) low-pass, cut-off 0.45 x the lower of the two rates, unity gain.
class P1PsResampler {
public:
    static constexpr int kOutRateHz = 192000;
    // `inRateHz` one of 48000 / 96000 / 192000 / 384000; resets the state.
    void configure(int inRateHz) { configure(inRateHz, kOutRateHz); }
    // Build 222 (TCI IQ): any two rates whose ratio is a power of two, up or
    // down (48 k .. 1536 k). Resets the state.
    void configure(int inRateHz, int outRateHz);
    [[nodiscard]] int outRateHz() const noexcept { return m_outRate; }
    void reset() noexcept;
    [[nodiscard]] int inRateHz() const noexcept { return m_inRate; }
    // Appends the 192 ksps output for `n` input samples to `out` as
    // interleaved I/Q doubles.
    void process(const std::complex<float>* in, int n, std::vector<double>& out);

private:
    int m_inRate = 0;
    int m_outRate = kOutRateHz;
    int m_up = 1;      // interpolation factor
    int m_down = 1;    // decimation factor
    int m_taps = 0;    // prototype length (a multiple of m_up)
    std::vector<float> m_h;                     // prototype, at m_up x the input rate
    std::vector<std::complex<float>> m_hist;    // doubled ring of input samples
    int m_histLen = 0;
    int m_pos = 0;
    int m_phase = 0;   // decimation: input samples since the last output
};

// IQ rounds per EP6 packet (both frames) for `nddc` DDCs.
[[nodiscard]] constexpr int p1RoundsPerPacket(int nddc) noexcept
{
    return 2 * static_cast<int>(hl2::kFramePayload / hl2::ep6RoundBytes(nddc));
}

}  // namespace AetherSDR::anan
