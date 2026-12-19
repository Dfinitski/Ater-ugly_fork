# Ater-ugly_fork build 1120

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build1120-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build1120-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-1120-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-1120-macOS-arm64.dmg` | open the disk image and double-click **Install AetherSDR**; read **READ ME FIRST** if macOS blocks the first start |

Windows, upgrading from build 1103: copy `AetherSDR.exe` **and the new `models` folder** (the
neural decoder models now come with the program). From an older build: unpack the whole archive.

## New since build 1103

### RTTY

- **RTTY mode** for the ANAN radios. The receiver's frequency is the mark frequency; mark is
  heard at 2125 Hz and space at the shift below, where the RTTY decoder looks for them. Default
  passband 500 Hz around the pair.
- **DeepRTTY**, a neural RTTY decoder (45.45 baud / 170 Hz), comes with the program. A list in
  the RTTY pane switches between DeepRTTY and the classic decoder at once. DeepRTTY's text
  arrives 4 ... 6 s late (it reads 6 s windows); at other speeds or shifts the classic decoder
  reads.
- **RTTY transmit, after MMTTY.** A keyboard under the received text:
  - what you type is sent; Backspace takes back a character not sent yet; Enter sends CR LF;
    the text sent is highlighted;
  - TX (also the Pause key), RX (back to receive when the buffer is sent), CLR, Esc (receive at
    once, the rest dropped), a Call field;
  - F1 ... F12 macros with an editor: %c the other station's call, %m my call, %r 599, %t UTC
    time, `\` back to receive after what is before it. Ready macros: CQ, ANS, 1ST, BTU, 73,
    QRZ, RPT, TU, RYRY;
  - a double click on a call in the received text puts it in Call;
  - while the buffer is empty the transmitter sends LTRS (diddle); MOX also transmits it.
  The signal is phase-continuous with shaped mark / space transitions; the transmitter's
  compressor and leveler are off in RTTY.

### CW

- **DeepCW and DeepFist models come with the program** (Windows, Linux AppImage, macOS); nothing
  is downloaded on first use any more.

### CAT and PTT

- **PTT by a serial line.** The CAT applet has a new PTT column (Off / RTS / DTR): a program on
  the other end of a virtual COM port pair (com0com, VSPE) keys the transmitter with that line
  of the port, as MMTTY does with RTS. No bridge script is needed. A short guide is shown under
  the table.
- **Serial & Controllers:** the PTT input now also keys in DIGU / DIGL (was refused there).

### Panadapter

- **The marker's level** is the scale's value at the marker's height, no longer the level of the
  bin under it.
- **Show Max in Filter** (Appearance → Meters): bubbles at the strongest points of the trace
  inside the active receiver's filter, with their levels. Peaks (1 ... 20), Hold (ms) and Drop
  (dB/s) settings. With it on, the marker has a third line: its level minus the strongest
  bubble's (negative when the marker is lower).
- **Band memory** no longer stores another band's panadapter width (1536 kHz after a restart).

### Noise reduction

- **The applet's height follows the method shown**, and the explanatory texts are left to the
  AetherRX window.
- **One noise reduction at a time, each receiver with its own.** Every receiver can have its
  own method (NR2, NNR or DFNR). The methods of the common audio (NR4, MNR, RN2, BNR) run only
  when no receiver has one: switching one on switches off the others. The METHOD line says whose
  method runs ("Receiver B · NR2", "Common audio · NR4").

## Not tested on a radio

Confirmed by the operator:
- Show Max in Filter bubbles.

Not confirmed yet:
- RTTY receive with DeepRTTY and with the classic decoder;
- RTTY transmit (level, cleanness, polarity on other decoders, the delay before receive);
- PTT by a serial line with MMTTY over a virtual port pair;
- the Serial & Controllers PTT input in DIGU / DIGL;
- the band memory fix;
- the bundled models in the Linux AppImage and on macOS;
- one noise reduction at a time with several receivers; the marker's difference line.

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).
For a drawing problem (a window that stays on the screen, a menu that does not open), add a
screenshot.

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-1120`. License: GPL v3.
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
