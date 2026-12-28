# AetherSDR — ANAN fork (Ater-ugly_fork)

> **This is an unofficial fork of [AetherSDR](https://github.com/aethersdr/AetherSDR) v26.10.4**
> for the **Apache Labs ANAN** transceivers over **openHPSDR Protocol 2 and Protocol 1** (the
> protocol is chosen automatically from what the radio answers), and -- experimental, since
> build 929 -- the **Micron-TRX (N7DDC) over USB**. It was developed on an ANAN-100D (Odyssey
> FPGA firmware). It is not affiliated with or supported by the AetherSDR project. Please report
> problems with this fork here, not upstream.

**What the fork adds**

- openHPSDR Protocol 2 and Protocol 1 backend for the ANAN radios: up to 4 receivers, TX, drive, attenuators, LNA, Alex filters
- PureSignal (WDSP calcc) with feedback attenuator auto-ranging, drive feed-forward with a
  learnt slope, manual per-band TX delay measurement, Thetis-style scheck; the correction is
  kept through failed calculations and settles in seconds after a drive change
- HW Diag, RGMII tune, PS amplifier view and wideband monitor dialogs
- S-meter calibration (correction, ATT and LNA compensation)
- Noise floor shown in dBm / 500 Hz at the ADC, independent of the sample rate, FFT size and zoom
- Automatic attenuator that holds the band noise a set margin (NF+) above the receiver's own noise
- Thetis-style Auto AGC on the same noise floor
- One TX audio chain (equalizer, compressor, ...) for the computer and the radio microphone
- ADC overload warning across the panadapter
- Per-model settings page (Setup → Radio → *your model*): model selection, microphone and
  connector options, PA level and power meter calibration
- **RTTY** receive and transmit: the DeepRTTY neural decoder (included) or the classic one, an
  MMTTY-style keyboard with macros
- **Digital modes built in — FT8, FT4, WSPR and JS8 (FTX)** — worked directly in the program's
  own window: no WSJT-X, JTDX or JS8Call, no virtual audio cable and no CAT link. The decoders
  take the receiver's I/Q, the transmit waveform goes straight to the modulator, and the mode's
  waterfall replaces the panadapter while FTX is on (decoders and window from MicronSDR, N7DDC)
- **FreeDV built in** — RADE, 1600, 700D and 700E as an FDV mode on the VFO flag, with FreeDV
  Reporter — on Windows, Linux and macOS (MicronSDR's modules for each system are included)
- **Diversity** (since build 1184) for the radios with two ADCs, over Protocol 2 and 1: a noise
  antenna on the second ADC cancels local noise, set by hand or automatically by WDSP 2.2.0's
  adaptive null estimator (Div applet and Div View window)

![FT8 in the FTX window of the program: the decodes on the left, the mode's waterfall in place of the panadapter on the right (ANAN-100D, 40 m)](docs/screenshots/ftx-ft8-anan100d.png)

## Supported transceivers

All radios that Thetis drives, with Protocol 2 or Protocol 1 firmware. The radio reports its
board, not its model, so for boards shared by several models pick yours in
**Setup → Radio → (model page) → Model**.

| Board (Discovery id) | Models | Receivers | ADCs | Filters | PureSignal | Mic / connector options | Status bar | Tested |
|---|---|---|---|---|---|---|---|---|
| Hermes (1) | ANAN-10, ANAN-100 | from DDC0 | 1 | Alex HPF + LPF | Protocol 1 only | — | supply V | no |
| Hermes II (2) | ANAN-10E, ANAN-100B | from DDC0 | 1 | Alex HPF + LPF | Protocol 1 only | — | supply V | no |
| Angelia (3) | ANAN-100D | from DDC2 | 2 | Alex HPF + LPF | yes | — | supply V | **yes** |
| Orion (4) | ANAN-200D | from DDC2 | 2 | Alex HPF + LPF | yes | mic PTT, tip/ring, bias | supply V | no |
| Orion II (5) | ANAN-7000DLE, ANAN-8000DLE, Orion MkII, Anvelina Pro3 | from DDC2 | 2 | band-pass RX1 + RX2 | yes | mic PTT, tip/ring, bias, RX2 ground on TX | PA V, PA current* | no |
| Saturn (10, 11) | ANAN-G2, ANAN-G2-1K | from DDC2 | 2 | band-pass RX1 + RX2 | yes | mic PTT, tip/ring, bias, XLR input, RX2 ground on TX | PA V, PA current | no |
| HermesC10 (20) | ANAN-G2E | from DDC0 | 1 | band-pass | — | — | PA V, PA current | no |

\* Orion MkII: supply voltage only, as in Thetis.

- The number of receivers (slices) comes from the radio's own DDC count, up to 4. Since build
  466 / 468 the boards with PureSignal also receive on its two DDCs (RX3 / RX4); PureSignal
  takes them back while it transmits.
- PureSignal over Protocol 2 is not available on the single-ADC boards: their receivers use
  DDC0/DDC1, which PureSignal needs for the feedback and the TX reference. Over Protocol 1 it
  is (Thetis' DDC plan).
- No ANAN reports a PA temperature over Protocol 2 or 1. The status bar shows the voltage and, while
  transmitting, the PA drain current ("Id") instead.
- Power meter, voltage, current and S-meter constants follow Thetis for each model. The PA level
  and power meter calibration on the model page let you match your radio.

### Protocol 1

ANAN-10/100 (Hermes), ANAN-10E/100B (Hermes II), ANAN-100D (Angelia), ANAN-200D (Orion) and
ANAN-7000DLE/8000DLE (Orion MkII) with Protocol 1 firmware work as well. The radio list shows such
a radio as "<model> (Protocol 1)"; a radio that answers both protocols is driven over Protocol 2.

- Receive: up to 4 receivers (RX3 / RX4 since build 468) up to 384 kHz (the Protocol 1 limit), attenuators, antennas, Alex
  filters, open collector outputs, ADC overload warning, speaker audio to the radio, wideband
  monitor.
- Transmit: SSB/AM/FM/digital, Tune, host CW, radio or PC microphone, radio PTT, drive and PA
  calibration as on Protocol 2.
- PureSignal (since build 220, untested on a radio).
- Diversity on ANAN-100D / 200D / 7000DLE / 8000DLE (since build 1201, untested on a radio;
  not together with receiver 3).
- Not yet over Protocol 1: the radio's internal CW keyer.
- Protocol 1 reports the ANAN-10E/100B as Hermes: select the model in Setup → Radio.
- Protocol 1 is new and has not been tested on a radio yet: try receive first, then transmit at
  low power, and report what you see.

### Micron-TRX (USB, experimental)

The Micron-TRX (N7DDC) is listed as "Micron-TRX (USB)" when the FTDI D2XX driver is installed.
One receiver at 48 kHz with its sound through the sound card; the panorama is the radio's own
band scope (a smooth zoom up to 1.536 MHz that never interrupts the sound); the RF Gain slider
is its attenuator. The WB window uses the second receiver (RX1). Transmit, the codec and
PureSignal are not there yet.

## Build 1203

Full notes: [docs/release-notes-build-1203.md](docs/release-notes-build-1203.md).

- **Diversity (new):** the Div applet for the radios with two ADCs, over Protocol 2 and 1 -- a
  noise antenna on the second ADC cancels local noise, by hand or automatically (WDSP 2.2.0's
  adaptive null estimator, Wideband / Passband); the Div View window with the settings, a polar
  plot to set the null by hand, its history and the readings. Guide:
  [English](docs/diversity/Diversity-Guide-EN.pdf), [Russian](docs/diversity/Diversity-Guide-RU.pdf)
  (also in the Windows archive's `Docs` folder).
- **FTX:** who hears me (PSK Reporter on the map); Share the transmitter (FTX borrows the other
  receiver's transmitter for its transmissions only); the Rx frequency window above Band
  activity; Band activity filters (CQ / to me / hide worked / DX / continent / country); RX=TX;
  FTX in the receiver applet's mode list; the RX / TX bands on the Mini-Pan.
- **Noise reduction:** the receivers' own noise reduction and the NR button are back; NR2 in CW
  and the digital modes again (CW: NR2 only); remembered per receiver for CW and the other
  modes, the common methods per mode group.
- **Panadapter:** only the transmitting receiver's panadapter switches to TX; the marker data in
  a translucent box with a shortcut; fine wheel tuning (1/10) with Ctrl or Shift.
- **Other:** no squeak with MON and a receiver heard on transmit; the TCI spot click sends the
  callsign; Appearance → Show DRM Button; the Ulanzi D100H over Bluetooth.

## Build 1163

Full notes: [docs/release-notes-build-1163.md](docs/release-notes-build-1163.md).

- **FT8 / FT4:** the received audio without time jumps (about a third more decodes) and a louder
  decoder input; the MTD removed again, the standard decoder decodes the band in parts at the
  same time (66 stations in about 1 s on a reference recording), callsigns shared between the
  parts; stations shown as they are decoded; Save WAVs and Decode WAV... (in its own thread).
- **Time correction:** one for all modes (FT and JS8); the field shows the correction applied.
- **RTTY:** a Log button -- the QSO into the ADIF log, to the logger (WSJT-X UDP) and to QRZ.com;
  `%m` takes My call of the FTX window.
- **Noise reduction:** all methods on the common audio again, one for all receivers; the receiver
  row's NR button removed.

## Build 1142

Full notes: [docs/release-notes-build-1142.md](docs/release-notes-build-1142.md).

- **FT8 / FT4 / WSPR:** the new `libftx` 1.30 (WSJT-X 3.0; copy it with the program). Its
  multi-threaded FT8 decoder (MTD) was removed again after this release (build 1151: it found
  fewer stations than the standard decoder); instead the standard decoder now decodes the band
  in parts at the same time, and `ALLCALL7.TXT` is no longer needed. The WSJT-X UDP protocol for loggers (JTAlert, Log4OM,
  GridTracker, ...), requests accepted on demand; a station map below the mode's waterfall, also
  in JS8 (click for the card, double-click to call).
- **RTTY:** macros can be sent again and again; the first transmission after start-up no longer
  goes out from the microphone; RTTY spots tune to RTTY and put the call into the Call field; a
  tuning scope (spectrum with mark / space markers, XY); DeepRTTY delay 0.5 / 1 / 4 s.
- **SWR protection:** half-second windows, the first 0.5 s of RF ignored, never below the power
  threshold; released on a band, antenna or mode change; "HIGH SWR" on the panadapter.
- **Panadapter:** the bubble on the S-meter's scale; the marker's level holds its peak. No more
  windows flashing at start-up.

Earlier notes: [build 1123](docs/release-notes-build-1123.md), [build 1120](docs/release-notes-build-1120.md), [build 1103](docs/release-notes-build-1103.md), [build 1076](docs/release-notes-build-1076.md), [build 1055](docs/release-notes-build-1055.md), [build 1039](docs/release-notes-build-1039.md), [build 994](docs/release-notes-build-994.md), [build 992](docs/release-notes-build-992.md), [build 959](docs/release-notes-build-959.md), [build 953](docs/release-notes-build-953.md), [build 929](docs/release-notes-build-929.md), [build 897](docs/release-notes-build-897.md), [build 880](docs/release-notes-build-880.md), [build 854](docs/release-notes-build-854.md), [build 807](docs/release-notes-build-807.md), [build 769](docs/release-notes-build-769.md), [build 744](docs/release-notes-build-744.md), [build 732](docs/release-notes-build-732.md), [build 713](docs/release-notes-build-713.md), [build 667](docs/release-notes-build-667.md), [build 636](docs/release-notes-build-636.md), [build 572](docs/release-notes-build-572.md), [build 557](docs/release-notes-build-557.md), [build 533](docs/release-notes-build-533.md), [build 494](docs/release-notes-build-494.md), [build 468](docs/release-notes-build-468.md), [build 444](docs/release-notes-build-444.md), [build 439](docs/release-notes-build-439.md), [build 413](docs/release-notes-build-413.md), [build 372](docs/release-notes-build-372.md), [build 336](docs/release-notes-build-336.md), [build 302](docs/release-notes-build-302.md), [build 265](docs/release-notes-build-265.md), [build 235](docs/release-notes-build-235.md), [build 220](docs/release-notes-build-220.md), [build 211](docs/release-notes-build-211.md), [build 190](docs/release-notes-build-190.md).

## Downloads

From the [Releases](https://github.com/Dfinitski/Ater-ugly_fork/releases) page:

- **Windows 10 / 11 x64:** `AetherSDR-ANAN-buildNNN-win64-portable.zip` (below).
- **Linux x86_64:** `AetherSDR-ANAN-build-NNN-x86_64.AppImage` — `chmod +x` and run; glibc 2.35 or
  newer (Ubuntu 22.04+, Debian 12+, Fedora 36+).
- **macOS 14.4+ on Apple silicon:** `AetherSDR-ANAN-build-NNN-macOS-arm64.dmg` — open it and drag
  AetherSDR to Applications, or double-click **Install AetherSDR** in the same window (it copies
  the app, lets macOS open it and starts it). The app is not notarized, so macOS stops it the
  first time:
  - macOS 15 Sequoia and newer: click **Done**, then **System Settings → Privacy & Security →
    Open Anyway** (right-click → Open no longer works there);
  - macOS 14 Sonoma: right-click the app → **Open** → **Open**;
  - if macOS says the app "is damaged", run
    `xattr -dr com.apple.quarantine /Applications/AetherSDR.app` in Terminal.

  The DMG's **READ ME FIRST** has the same steps.

## Windows portable build

Download the ZIP from the [Releases](https://github.com/Dfinitski/Ater-ugly_fork/releases) page,
unpack it to any folder and run `AetherSDR.exe`. No installer is needed. If the program does not
start, install the Microsoft Visual C++ 2015–2022 x64 runtime (`vc_redist.x64.exe`, included in
the ZIP).

The fork version is identified by its build number (`AETHER_FORK_BUILD` in
`src/core/ForkBuild.h`, also shown in Help → About); releases are tagged `build-NNN`.

## Reporting a problem

Open an [issue](https://github.com/Dfinitski/Ater-ugly_fork/issues) and attach the log of the
session where the problem happened.

1. Reproduce the problem, then close AetherSDR (the log is complete once the program exits).
2. Open the log folder:
   - from the program: **Tools → Open Logs**, or
   - in Explorer: `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`
     (usually `C:\Users\<you>\AppData\Local\AetherSDR_ugly_fork\logs`; builds before 449:
     `...\AetherSDR\logs`);
   - Linux and macOS: Tools → Open Logs shows the folder.
3. Attach the newest file, `aethersdr-YYYYMMDD-HHMMSS.log`. A new file is started each time the
   program runs, named by date and time. If the program closed unexpectedly, also attach the
   `aethersdr-crash-*.txt` and `aethersdr-crash-*.dmp` files from the same folder.

In the issue, please say:
- the radio model, its protocol (1 or 2) and the model selected on the Setup → Radio page;
- the build number;
- what you did and what went wrong.

License: GPL v3, same as upstream (see `LICENSE`). Features inherited from AetherSDR v26.10.4 are
listed below.

---

![AetherSDR Screenshot](docs/assets/screenshot-3dstackedtrace.JPG)

## Features inherited from AetherSDR

- **GPU-accelerated spectrum & waterfall** — QRhi rendering (OpenGL/Metal/D3D11) with a per-pixel FFT trace at up to **60 fps**, an optional **3D stacked-trace** mode, ~71% less CPU than the paint path, GPU-composited slice flags and multi-GPU adapter selection
- **AetherTX and AetherRX** — the transmit and receive chains, one window each. AetherTX is the channel strip (gate, EQ, compressor, de-esser, tube, AetherVoice exciter, reverb, brickwall limiter) with a preset library and scope; AetherRX puts noise reduction, gate, EQ, compressor, tube, AetherVoice and the output meter on tabs down its left edge
- **Seven client-side noise-reduction engines**, each denoising left and right independently so pans and diversity survive them — NR2 (spectral), RN2 (RNNoise), NR4 (libspecbleach), NNR (WDSP's Neural Noise Reduction), DFNR (DeepFilterNet3), BNR (the NVIDIA Maxine denoiser, in-process on a local RTX/GeForce GPU, Linux + Windows — `docs/nvidia-bnr.md`) and MNR (macOS)
- **AetherModem packet radio** — KISS-over-TCP TNC, connected-mode AX.25 BBS, a personal mailbox, a WIDE1-1 fill-in digipeater, and an **APRS client** (station table, GPS beacon, messaging) on a Direwolf-derived VHF demodulator
- **SpotHub** — DX Cluster, RBN, WSJT-X, POTA, FreeDV Reporter, N1MM+/DXLog contest bandmap, the EiBi shortwave schedule and the KiwiSDR DX Community database, with auto-mode switch and per-feed colouring
- **Local voice keyer** — twelve PC-microphone recordings up to 30 seconds each, with preview, import/export and F1–F12 playback
- **CW operator suite** — ggmorse plus download-on-demand DeepCW and DeepFist receive decoders where ONNX Runtime is available (ggmorse only on Intel macOS), MIDI/keyboard straight-key and iambic paddles with full QSK, optional Quindar tones
- **Copy Assist (speech-to-text)** — on-device transcription of received voice via whisper.cpp, docked under the waterfall with confidence colour-coding, optionally from the audio before noise reduction. CPU or GPU (Vulkan/Metal, auto-detected), download-on-demand models, optional remote OpenAI-compatible endpoint. Not in the Intel macOS build — see `docs/asr-copy-assist.md`
- **FreeDV RADE** — AI digital-voice codec with a client-side neural encoder/decoder
- **AetherMap (PSK Reporter) overlays** — optional global precipitation (LibreWXR, with NOAA, ECCC and EUMETNET OPERA regional radar backups and a per-provider legend), NOAA/NWS weather radar with observation playback (`docs`) and a NASA/GSFC VIIRS night-lights layer that fades through civil twilight (`docs`), on both the 2D map and 3D globe
- **Workspace canvas** — place pans and applets freely as resizable, layered items with edge and grid snapping, across several windows if you want them. Named workspaces recall which applets are open as well as where they sit, and bind to radio profiles. Off by default; the Classic shell is unchanged until you enable it
