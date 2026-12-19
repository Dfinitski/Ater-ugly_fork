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

## Build 1120

Full notes: [docs/release-notes-build-1120.md](docs/release-notes-build-1120.md).

- **RTTY:** RTTY mode for the ANAN radios; DeepRTTY neural decoder included, switchable with the
  classic one in the RTTY pane; RTTY transmit after MMTTY -- a keyboard with F1 ... F12 macros
  (%c %m %r %t, `\` back to receive), Call field, Pause / Esc.
- **CW:** DeepCW and DeepFist models included, nothing downloaded.
- **CAT and PTT:** PTT by the RTS / DTR line of a virtual COM port pair in the CAT applet (no
  bridge script); the Serial & Controllers PTT input also keys in DIGU / DIGL.
- **Panadapter:** the marker shows the scale's level at its height; Show Max in Filter bubbles
  (Peaks, Hold, Drop) and the marker's difference to the strongest one; band memory no longer
  stores another band's width.
- **Noise reduction:** the applet's height follows the method; one noise reduction at a time,
  each receiver with its own (NR2 / NNR / DFNR), the common audio's (NR4 / MNR / RN2 / BNR) only
  when no receiver has one; the METHOD line says whose method runs.

## Build 1103

Full notes: [docs/release-notes-build-1103.md](docs/release-notes-build-1103.md).

- **PureSignal:** the correction is no longer dropped by failed calculations (a simpler curve
  over the samples there are); it settles in seconds after a drive change; no spike at small
  amplitudes; correction up to 3.0; the feedback attenuator follows the drive by a learnt slope,
  kept per band; switching PureSignal off really removes the correction.
- **Transmit:** TUNE with Two Tone works with the computer's microphone; TCI digital modes no
  longer follow the microphone sliders; SSB power no longer low at start; microphone bias sent
  at every connect.
- **Connecting:** a copy claims its radio before connecting and keeps it on link loss; radios of
  one board told apart by IP; look for a radio at a typed IP ("+"); Radio Setup → Network shows
  the connection and the radios found.
- **Windows:** HW Diag with ADC data line LEDs (Odyssey-3) and a height that follows its content;
  Flex leftovers and GPS gone from Radio Setup; shortcut for the detached applet panel; the "+"
  no longer cut; logo click → GitHub page; macOS disk image with an installer.

## Build 1076

Full notes: [docs/release-notes-build-1076.md](docs/release-notes-build-1076.md).

- **PA Protection** on the radio's model page: with the SWR and the forward power both over their
  thresholds the power goes down at once to the power threshold; it comes back after 3 s of good
  SWR. Not on TUNE.
- **VOX** in the microphone applet (trigger level, delay, anti-VOX), shown with Appearance →
  Show VOX Settings; it keys like the radio's microphone PTT, MOX lit.
- **Filters:** receive filter length for Voice and CW, a transmit Voice filter row, Default
  buttons.
- **Two copies:** `--profile NAME` gives a copy its own settings; two copies no longer compete
  for one radio; at start the screen is laid out for the radio used last.
- **Sound:** no crackles on the computer's sound card; the exclusive output follows Device
  Buffer.
- **FTX:** the waterfall goes on after TUNE.
- **Panadapter:** no cursor readout under windows lying over it.
- **Applets:** the detached panel stays above the main window, with the close button only;
  floating applets survive closing it; no empty Aetherial Audio windows after a restart.

Earlier notes: [build 1055](docs/release-notes-build-1055.md), [build 1039](docs/release-notes-build-1039.md), [build 994](docs/release-notes-build-994.md), [build 992](docs/release-notes-build-992.md), [build 959](docs/release-notes-build-959.md), [build 953](docs/release-notes-build-953.md), [build 929](docs/release-notes-build-929.md), [build 897](docs/release-notes-build-897.md), [build 880](docs/release-notes-build-880.md), [build 854](docs/release-notes-build-854.md), [build 807](docs/release-notes-build-807.md), [build 769](docs/release-notes-build-769.md), [build 744](docs/release-notes-build-744.md), [build 732](docs/release-notes-build-732.md), [build 713](docs/release-notes-build-713.md), [build 667](docs/release-notes-build-667.md), [build 636](docs/release-notes-build-636.md), [build 572](docs/release-notes-build-572.md), [build 557](docs/release-notes-build-557.md), [build 533](docs/release-notes-build-533.md), [build 494](docs/release-notes-build-494.md), [build 468](docs/release-notes-build-468.md), [build 444](docs/release-notes-build-444.md), [build 439](docs/release-notes-build-439.md), [build 413](docs/release-notes-build-413.md), [build 372](docs/release-notes-build-372.md), [build 336](docs/release-notes-build-336.md), [build 302](docs/release-notes-build-302.md), [build 265](docs/release-notes-build-265.md), [build 235](docs/release-notes-build-235.md), [build 220](docs/release-notes-build-220.md), [build 211](docs/release-notes-build-211.md), [build 190](docs/release-notes-build-190.md).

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
