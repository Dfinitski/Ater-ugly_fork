# Ater-ugly_fork build 1237

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build1237-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build1237-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-1237-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-1237-macOS-arm64.dmg` | open the disk image and double-click **Install AetherSDR**; read **READ ME FIRST** if macOS blocks the first start |

Windows, upgrading from build 1229: copy `AetherSDR.exe` only. From build 1216 or 1203: the same
(and, if you keep them, the diversity guides in `Docs`, updated in 1229). From build 1163: the
same. From build 1142: also the seven copies of the FT8 library `libftx-part1.dll` ...
`libftx-part3.dll`, `libftx-file0.dll` ... `libftx-file3.dll` (without them the program makes
its own copies in its data folder); `ALLCALL7.TXT` is no longer needed. From build 1123 or 1120:
copy `libftx.dll` too. From build 1103: also the `models` folder. From an older build: unpack
the whole archive.

## New since build 1229

### FM applet (repeaters, also through a transverter)

A new **FM** button on the applet bar (its window: **FM Repeater**). It can be taken off the
bar with **View -> Appearance -> Title Bar -> FM Applet** (on by default); off, all its
options stop as well (simplex, no tones).

- **CTCSS tone squelch:** the receiver is heard only while the station sends the chosen tone
  (the 50 standard tones); a lamp shows TONE / no tone. The decoder opens about 0.3 s after the
  carrier and ignores the neighbouring tones (1.4 ... 2.5 Hz away).
- **SCAN** finds which tone a station sends (about a second); **Use** takes it.
- **Remove the tone from the audio:** a notch keeps the sub-audible tone out of the loudspeaker.
- **CTCSS on transmit:** the receive tone (**= RX**) or its own, and its level in % of the
  deviation.
- **Deviation:** 5 or 2.5 kHz -- the whole FM signal, speech first, on transmit and receive.
- **CALL TONE 1750 Hz:** with **Beep** checked, every FM transmission starts with a 1750 Hz beep
  of the length and level set (many European repeaters open on it). It never keys the
  transmitter by itself.
- **Repeater offset:** SIMPLEX / - / +, the standard offsets (100 kHz ... 28 MHz) or one's own in
  kHz, and **REV** (listen on the repeater's input).
- **The transmit frequency with the offset is checked:** on the radio's own bands against the
  band plan, through a transverter against its band; the transmitter must also stay in the band
  of the receive frequency. Otherwise transmit is refused, and the applet says why. A line shows
  RX and TX frequencies with the offset.
- **Profiles:** six buttons for each band (10 m, and 6 m and up), each a repeater's settings
  (offset, direction, tones, deviation, beep). A click recalls one (the frequency is not
  changed); holding the button or the right-click menu saves the current settings, renames
  (the repeater's call, say) or clears it. The button shows the name or the frequency. The
  profile in use comes back with its band.

## Not tested on a radio

Not confirmed yet:
- the FM applet on the air: the tone squelch, CTCSS, the 1750 Hz beep, the repeater offset through
  a transverter;
- from build 1229: the diversity null across the whole panadapter, the ROT applet, two or more
  MIDI controllers at once, the Break-in checkbox.

## Community

News, new builds, help and videos: the Facebook group
[AetherSDR for ANAN](https://www.facebook.com/groups/aethersdrforanan/).

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).
For a drawing problem (a window that stays on the screen, a menu that does not open), add a
screenshot.

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-1237`. License: GPL v3.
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
