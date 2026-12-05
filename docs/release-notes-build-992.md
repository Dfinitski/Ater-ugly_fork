# Ater-ugly_fork build 992

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build992-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build992-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-992-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-992-macOS-arm64.dmg` | not notarized: right click → **Open** the first time |

Windows, upgrading from build 959: copying `AetherSDR.exe` is enough. From an older build:
unpack the whole archive.

## New since build 959

### Transmit

- **TUNE: the carrier is heard and seen in SSB.** In USB / LSB the TUNE carrier now sits
  700 Hz inside the passband (700 Hz above the dial in USB, below it in LSB) instead of on the
  dial, so it is a 700 Hz tone in the receiver and on the panadapter; other modes keep it on the
  dial. It is heard in MON too.
- **TUNE: Two Tone works.** With Two Tone chosen in the TUNE button's right-click menu, TUNE in
  USB / LSB sends the two-tone of the PureSignal panel (its frequencies and level) on the
  transmit sideband.
- **External tuner control, by the protocols.** The tuner is enabled by default and its control
  bit follows TUNE: Protocol 2 -- General packet byte 58 bit 1 (Apollo_enable) plus the TUNE bit
  of the High Priority packet; Protocol 1 -- C0 0x12, C2 0x08 (tuner enabled, always) and 0x10
  (tune, during TUNE). The bit is cleared on every end of a transmission (also MOX, the TUNE
  watchdog, CAT) and at every session start.
- **An overdriven microphone no longer makes harmonics.** Past full scale the audio was
  flat-topped before the transmit DSP, whatever the ALC did afterwards; it now reaches the DSP
  as it is and the ALC limits it after the transmit filter.
- **Transmit graphic EQ: changes apply while transmitting** (they waited for receive).
- **TX panadapter with PureSignal on: the signal itself.** It showed the coupler feedback, which
  looked like anything but the signal when the feedback was poor; it now shows the transmitted
  signal before the PureSignal correction.
- **MON on the radio's speaker.** The monitor reached the radio's codec twice, with a varying
  delay between the two copies, so it could vanish or come and go while transmitting (most often
  with PureSignal on). It now goes once. More detail in the log line `ANAN MON this over`.

### Noise reduction

- **NR2: Reduction, Naturalness, Smoothing and Voice Threshold are back.** The radio's NR2 had
  them hidden; they now act on it (the mask ceiling, the mask floor, the mask smoothing in time
  and the speech-presence threshold), as in AetherSDR's own NR2. **After AGC** still moves NR2
  behind the AGC (before it by default). Note: with the default Smoothing (0.85) and Reduction
  (1.00) NR2 sounds a little softer than in build 959.

### Panadapter and waterfall

- **Waterfall past the captured band: noise instead of empty fields.** Each waterfall row now
  goes on past the band the radio captures with synthetic noise of the band's own level and
  spread, and where no row reaches at all the waterfall is filled with that noise. After a drag
  past the captured band, a retune or a zoom-out the older rows no longer show empty fields; the
  noise moves with the waterfall.
- **Panadapter header buttons.** Docked: the pop-out arrow and the close button on the top row,
  and below them a curved arrow that pops the panadapter out **and minimizes the main window**.
  Popped out: an arrow that docks it back (and restores the main window if it was minimized).
  The buttons are centred over the dBm scale strip. Minimize / Maximize left the floating
  panadapter's right-click menu (the arrows do it; docking stays in the menu).
- **Slice title and zoom buttons at the bottom** (Appearance → Panadapter) stay above the CW
  decoder's panel instead of under it.

### Bottom bar

- **AetherDSP presets** (Appearance → Bottom Panel → Show AetherDSP Presets): AeR1 ... AeR4
  (AetherRX) over AeT1 ... AeT4 (AetherTX). A click applies the preset, a click on the lit one
  gives your own settings back; right-click → **Save** stores the current chain in that slot.
  The two groups are independent, at most one lit in each.

## Not tested on a radio

None of these changes is confirmed on a radio yet: the TUNE carrier offset and the two-tone
TUNE, the tuner bits, the microphone overdrive, the transmit EQ, the TX panadapter with
PureSignal, MON on the radio's speaker, the NR2 sliders, the waterfall noise fill, the
panadapter header buttons and the AetherDSP presets.

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-992`. License: GPL v3.
Vintage meter photo: "S-Meter (ICOM IC-732 HF Transceiver)" by Chaz360, Wikimedia Commons
(https://commons.wikimedia.org/wiki/File:ICOM_IC-732_S-Meter.jpg), licensed CC BY-SA 4.0
(https://creativecommons.org/licenses/by-sa/4.0/); modified: the needle retouched out (the
program draws it), the light version recoloured; the modified pictures are under the same
licence (`resources/meterfaces/README.md`). ICOM is a trademark of Icom Inc.; the program is not
affiliated with or endorsed by Icom Inc. or the photographer.
FDK-AAC: Fraunhofer FDK AAC Codec Library, its own licence (`licenses/fdk-aac/NOTICE`; in the
macOS app `Contents/Resources/libfdk-aac.NOTICE`).
FTX / JS8 / FreeDV modules, built by N7DDC: `libftx` -- WSJT-X's decoders and encoders
(K1JT and the WSJT-X team; WSPR: K1JT, K9AN), GPL v3; `libjs8` -- JS8Call's decoder (W6BAZ),
GPL v3; `libfdv` -- FreeDV (RADE, codec2: David Rowe and the FreeDV team), BSD / LGPL-2.1 for
codec2. `cty.dat` by AD1C. MIDI: RtMidi 6.1.0 (Gary P. Scavone), MIT-style licence
(`third_party/rtmidi/LICENSE`). Exclusive sound output (Windows): PortAudio, MIT-style licence.
