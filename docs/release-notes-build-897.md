# Ater-ugly_fork build 897

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, and the Hermes-Lite 2. Windows, Linux and macOS (Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build897-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build897-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-897-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-897-macOS-arm64.dmg` | not notarized: right click → **Open** the first time |

Windows, upgrading from build 880 or 854: copying `AetherSDR.exe` is enough. From an older
build: unpack the whole archive.

## New since build 880

### Side panels and title bar

- **View → Appearance → Title Bar → Show 2 Side Panels:** a fourth panel button in the title
  bar (a window with a strip on both sides) shows **two applet panels, one on each side of the
  panadapter**. The main panel stays on its side with the applet buttons and the S-Meter; the
  second one holds applets only and starts empty. Drag an applet's title bar to the other panel
  to move it there (it floats over the panadapter on the way and docks where it is dropped).
  The two-panel layout is remembered on its own; the one-panel layout is not changed by it.
  In two-panel mode the panel cannot be popped out, so its pop-out button is hidden; the left /
  right buttons go back to one panel on that side.
- **View → Appearance → Title Bar → Simple Power Button:** the radio's tab in the title bar
  becomes a square power button with the power symbol, lit while the radio is connected (the
  link heartbeat glows on it, link lost blinks red). A click starts / stops the radio as before;
  the radio's name is in the tooltip.

### Panadapter

- **Detach Flag to Applet:** closing the flag's applet brought the flag back on the panadapter
  empty (only its close / lock / record buttons) -- fixed.
- **Slice title** at the top left is as dim as the zoom text.
- **View → Appearance → Panadapter:** **Zoom on Bottom** (the zoom row and indicators at the
  bottom right of the waterfall; the bottom-left choice is gone, a saved bottom left becomes
  bottom right) and **Slice on Bottom** (the slice title at the bottom left of the waterfall),
  both on the same semi-transparent backdrop.
- **Spots: SpotHub → Display → Fill** next to Levels: as many spot rows as fit between Position
  and the bottom of the spectrum, so a taller panadapter shows more rows before spots group
  into "+N". Off: the Levels count, as before.

### Meters

- **View → Appearance → Meters → Show SWR on S-Meter:** while transmitting, "SWR 1.05" at the
  bottom right of the S-meter (the multi meter's reading): green up to 2.00, yellow up to 3.00,
  red above; "SWR _.__" when the radio measured none. Drawn face only, not the Icom photo face.
- **Odyssey:** the TX power needle that jumped to the previous transmission's value at the start
  of a new one was the radio holding its last coupler reading during receive; it is fixed in
  the Odyssey firmware (no change in the program).

### Receive audio

- **Setup → ANAN Hardware → Microphone & Connectors:** **Auto Mute RX B-D on TX** and
  **Auto Mute RX A on VFO B-D TX** (Thetis' "Auto Mute RX2 on TX" / "Auto Mute RX1 on VFO B TX"
  for our receivers A ... D). Both on by default. The sub-receivers A' / B' follow their own
  receiver.

### MIDI (to match Thetis)

- Receive: NB2, Noise Blanker Level, APF Bandwidth, AGC Auto, AGC Mode Down, Filter Low / High
  / Bandwidth / Shift knobs (50 Hz steps), RF Gain (ATT) Knob, Zero Beat (CW), Sub RX Volume
  (A' / B').
- Frequency and VFO: Tune Up / Down 100 kHz, Toggle TX VFO, VFO A > B, VFO B > A, VFO Swap,
  Quick Mode Save / Restore, Pan Center.
- Transmit: Speech Processor Level, CW Break-In, PureSignal On/Off, TX Filter Low / High knobs,
  CWX Macro F1 ... F12, CWX Stop.

### CAT

- **Auto-information** (the radio reporting frequency changes by itself): **AI2 / AI3**, which
  TS-2000 loggers send, switched it **off** -- only AI1 worked. Any non-zero AI / ZZAI now turns
  it on (as in Thetis), it works when the logger enables it before the radio is connected, and
  it reports VFO B (FB) too. "AI;" answers the level that was set.
- **TS-2000:** AG 0-255, GT, IF / OI with the real RIT / XIT, SM 0-30, SQ, RG, PR; BD / BU change
  band; FB falls back to VFO A. **Thetis dialect:** ZZNB, ZZBI, ZZLB, ZZLF, ZZAR / ZZAS, ZZCP,
  ZZCS, ZZBD / ZZBU, ZZFI / ZZFJ (filter presets).

### TCI

- **rx_volume / rx_balance** per channel in dB (trx, channel, value), the old two-value form
  still taken; **agc_mode** names as in the specification; **sql_level** and **mon_volume** in
  dB; the start-up messages in the order ExpertSDR and Thetis send them; **vfo_limits** 1 kHz ...
  75 MHz.
- **CW:** `cw_msg` in the TCI form (trx, prefix, callsign, suffix; "_" empty, "CALL$3" three
  times) -- it used to key the whole line with its commas; the TCI text escapes (`^` `~` `*`),
  the prosigns `|SK|` `|AR|` `|KN|` `|BT|` ... and the speed steps `>` / `<` as Thetis takes them;
  `cw_macros_speed_up` / `_down`. The log now shows every TCI CW command and the speed the keyer
  gets (a report of macros sent at the maximum speed without PTT is being looked into).

## Not tested on a radio

Reported working: the Auto Mute boxes; the flag coming back whole from its applet. Not confirmed yet: the two side panels, the
simple power button, Show SWR on S-Meter, Slice / Zoom on Bottom, the spot Fill, the new MIDI
parameters, the CAT and TCI changes (CAT auto-information with a contest logger, TCI CW from a
logger); PureSignal on the Hermes-Lite 2 (since 744, no HL2 available).

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-897`. License: GPL v3.
Vintage meter photo: "S-Meter (ICOM IC-732 HF Transceiver)" by Chaz360, Wikimedia Commons
(https://commons.wikimedia.org/wiki/File:ICOM_IC-732_S-Meter.jpg), licensed CC BY-SA 4.0
(https://creativecommons.org/licenses/by-sa/4.0/); modified: the needle retouched out (the
program draws it), the light version recoloured; the modified pictures are under the same
licence (`resources/meterfaces/README.md`). ICOM is a trademark of Icom Inc.; the program is not
affiliated with or endorsed by Icom Inc. or the photographer.
FDK-AAC: Fraunhofer FDK AAC Codec Library, its own licence (`licenses/fdk-aac/NOTICE`; in the
macOS app `Contents/Resources/libfdk-aac.NOTICE`).
FTX / JS8 / FreeDV modules, built by MicronSDR (N7DDC): `libftx` -- WSJT-X's decoders and encoders
(K1JT and the WSJT-X team; WSPR: K1JT, K9AN), GPL v3; `libjs8` -- JS8Call's decoder (W6BAZ),
GPL v3; `libfdv` -- FreeDV (RADE, codec2: David Rowe and the FreeDV team), BSD / LGPL-2.1 for
codec2. `cty.dat` by AD1C. MIDI: RtMidi 6.1.0 (Gary P. Scavone), MIT-style licence
(`third_party/rtmidi/LICENSE`). Exclusive sound output (Windows): PortAudio, MIT-style licence.
