# Ater-ugly_fork build 1123

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build1123-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build1123-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-1123-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-1123-macOS-arm64.dmg` | open the disk image and double-click **Install AetherSDR**; read **READ ME FIRST** if macOS blocks the first start |

Windows, upgrading from build 1120: copying `AetherSDR.exe` is enough. From build 1103: copy
`AetherSDR.exe` **and the `models` folder** (the neural decoder models come with the program since
build 1120). From an older build: unpack the whole archive.

## New since build 1120

### Transmit -- important fix

- **No more silent transmission after start-up.** Since build 1069, changing the transmit filter
  length (Setup -> Filters -> Voice TX, or a switch between voice and the digital modes / CW,
  which use 16384 taps) could leave the modulator switched off: the log showed
  `discard refused; transmit disabled until reconfigured` and every transmission was empty.
  It struck right at start-up for anyone starting in DIGU / DIGL / CW with a Voice TX length
  other than 16384 (the default is 4096) -- WSJT-X over TCI, CAT, MOX, everything. Moving the
  Voice TX setting sometimes brought it back. Fixed.

### Spots

- **Spot labels no longer slide under the frequency scale.** They stay inside the spectrum;
  those that do not fit there go straight to free room at the top of the waterfall (dotted line
  from the waterfall's top). Only spots that fit in neither become the "+N" badge, at the foot of
  the waterfall. Labels on the waterfall work like the others: hand cursor, tooltip, click to
  tune, right-click menu.

### Marker (Show Markers Data)

- **The level is the signal under the cross again** (strongest point of the trace within 3
  pixels of the cross, in dBm and S units), no longer the scale's value at the cross's height.
- **On the waterfall too:** hovering shows the frequency and the current level of the signal at
  that frequency.
- **Show Max in Filter:** the marker's third line (that level minus the strongest bubble's) is
  shown as long as the option is on ("Δ --- dB" when there is nothing to compare). **Peaks 0**
  hides the bubbles but still measures the strongest one for the third line.

## Not tested on a radio

Confirmed by the operator:
- Show Max in Filter bubbles.

Not confirmed yet:
- the transmit fix (start in DIGU / CW, then transmit at once; the log must not show
  `discard refused`);
- spot labels on the waterfall;
- the marker's level under the cross and on the waterfall; Peaks 0;
- from build 1120: RTTY receive and transmit, PTT by a serial line, the Serial & Controllers
  PTT input in DIGU / DIGL, the band memory fix, the bundled models on Linux and macOS, one
  noise reduction at a time with several receivers.

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).
For a drawing problem (a window that stays on the screen, a menu that does not open), add a
screenshot.

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-1123`. License: GPL v3.
Neural decoder models (in `models/`, each with its licence): DeepRTTY (e04/DeepRTTY), MIT;
DeepCW, AGPL-3.0; DeepFist, GPL-3.0-or-later (see `THIRD_PARTY_LICENSES`).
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
PureSignal engine: WDSP 2.10 with this fork's patches (`third_party/wdsp/AETHERSDR-PATCHES.md`).
