# Ater-ugly_fork build 1229

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build1229-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build1229-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-1229-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-1229-macOS-arm64.dmg` | open the disk image and double-click **Install AetherSDR**; read **READ ME FIRST** if macOS blocks the first start |

Windows, upgrading from build 1216: copy `AetherSDR.exe` only (and, if you keep them, the
diversity guides in `Docs`, updated). From build 1203: the same. From build 1163: the same. From
build 1142: also the seven copies of the FT8 library `libftx-part1.dll` ... `libftx-part3.dll`,
`libftx-file0.dll` ... `libftx-file3.dll` (without them the program makes its own copies in its
data folder); `ALLCALL7.TXT` is no longer needed. From build 1123 or 1120: copy `libftx.dll`
too. From build 1103: also the `models` folder. From an older build: unpack the whole archive.

## New since build 1216

### Diversity

- **The null across the whole panadapter (Wideband):** the interference is now cancelled over
  the whole received span (192 kHz and wider), not only around the receive frequency. Before,
  the null was deep at the centre and weakened towards the edges, so a second and a third
  interference source (a car charger's harmonics, say) stayed on the waterfall. The estimator
  measures how the needed correction changes across the band -- the delay between the two
  antennas' paths and the difference of their filters -- and the mixer applies it at every
  frequency. In a simulation with 0.5 ... 2.6 us of delay between the paths, interference 70 kHz
  off the centre went from -13 ... +1 dB to -47 ... -57 dB. The guide (`Docs`) is updated.

### Rotator

- **ROT applet:** an antenna rotator through **PSTRotator** (its UDP Control, port 12000; the
  heading comes back on 12001) or a **Hamlib rotctld** server (TCP, port 4533). The dial shows
  the rotator's heading (white) and the one asked for (orange): a click on the dial turns the
  rotator there. A heading field with Turn (or Enter), Stop and Park; the connection comes back
  by itself after a break and at the next start if it was on. The ROT button is shown with
  **View -> Appearance -> Title Bar -> Rotator Applet** (off by default).

### MIDI

- **Several MIDI controllers at once:** each device in the MIDI mapping window has its own
  Connect / Disconnect, and all those connected are opened again at the next start, any number
  of them. A binding remembers the device it was learned from, so the same knob on two
  controllers can do two different things; the manual form has a Device choice (Any device or
  one controller). Bindings made before this build work with any device.
- **New functions:**
  - **Mute (PC Audio + Codec)** -- mutes the computer's audio and the radio's codec together
    (the crosses on both volume controls), a second press unmutes;
  - **Sub RX on/off (active RX)** -- the active receiver's sub receiver;
  - **Split ON** -- the transmitter goes to the next open receiver, in the order: the active
    receiver's sub receiver, receiver B, its sub receiver, receivers C and D; nothing happens if
    no other receiver is open;
  - **Split OFF** -- the transmitter comes back to the active receiver.

### CW

- **Break-in** checkbox in the CW applet (on by default). Off: the paddles or key on the radio
  key only the sidetone, and the radio goes to transmit with MOX, PTT or the foot switch only.
  Over Protocol 2 the radio's own break-in is switched with it; over Protocol 1 the program no
  longer raises MOX from the paddles. CW Demo is not affected.

### Other

- The slider handles in Setup, the RC-28 and FlexControl windows and the PSK Reporter map are
  round again (they were taller than wide and flat on top).

## Not tested on a radio

Not confirmed yet:
- the diversity null across the whole panadapter;
- the ROT applet with PSTRotator and with Hamlib rotctld;
- two or more MIDI controllers at once, and the new MIDI functions;
- the Break-in checkbox over Protocol 1 and 2.

## Community

News, new builds, help and videos: the Facebook group
[AetherSDR for ANAN](https://www.facebook.com/groups/aethersdrforanan/).

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).
For a drawing problem (a window that stays on the screen, a menu that does not open), add a
screenshot.

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-1229`. License: GPL v3.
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
PureSignal and diversity engine: WDSP 2.10 with this fork's patches, including the Diversity
Mixer and Adaptive Null Estimator of WDSP 2.2.0 and the NNR layer with its CW models of
WDSP 2.1.1, by Warren Pratt, NR0V
(`third_party/wdsp/AETHERSDR-PATCHES.md`).
