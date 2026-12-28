# Ater-ugly_fork build 1203

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build1203-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build1203-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-1203-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-1203-macOS-arm64.dmg` | open the disk image and double-click **Install AetherSDR**; read **READ ME FIRST** if macOS blocks the first start |

Windows, upgrading from build 1163: copy `AetherSDR.exe` only. From build 1142: also the seven
copies of the FT8 library `libftx-part1.dll` ... `libftx-part3.dll`, `libftx-file0.dll` ...
`libftx-file3.dll` (without them the program makes its own copies in its data folder);
`ALLCALL7.TXT` is no longer needed. From build 1123 or 1120: copy `libftx.dll` too. From build
1103: also the `models` folder. From an older build: unpack the whole archive.

## New since build 1163

### Diversity (new)

For radios with two ADCs (ANAN-100D, 200D, 7000DLE, 8000DLE, Orion MkII, G2), over Protocol 2
and Protocol 1: receiver A (RX1) is made from the mix of the two ADCs on its frequency, so a
noise antenna on the second ADC (the RX2 input) can cancel local noise heard by the main
antenna. The mixer and the adaptive null estimator are those of WDSP 2.2.0 (Warren Pratt,
NR0V), added to this fork's WDSP.

A guide in English and Russian comes with the Windows archive (`Docs/Diversity-Guide-EN.pdf`,
`Docs/Diversity-Guide-RU.pdf`; also in the source, `docs/diversity/`).

- **Div applet** (new button **Div** on the applet bar): **DIV** on / off, **AUTO** (the
  estimator finds and follows the gain and phase of the noise antenna), **Wideband** (noise
  across the band: switching supplies, power lines -- nothing to press) or **Passband** with
  **Acquire** (interference in the passband only: press it in a pause, while only the
  interference is heard), the estimator's state, **Gain** / **Phase** for the manual setting,
  **Hear** Main / Aux / Mix, the reference ADC (ADC1 / ADC2).
- **Div View...** opens the Diversity window: Hold, Combine, To Manual, Restart, the
  estimator's settings, the multiplier on a polar plot (with AUTO off, click or drag on it to
  set the manual gain and phase), the history of the null and every reading.
- Protocol 2: works with receivers 1 and 2 (receivers 3 / 4 use the same DDCs); while
  PureSignal transmits, the estimator waits. Protocol 1: not together with receiver 3;
  PureSignal does not interrupt it. Over Protocol 1 a retune may move the phase between the two
  ADCs' streams (AUTO follows it; a manual setting may need a touch).

### FTX (FT8 / FT4 / WSPR / JS8)

- **Who hears me**: the PSK Reporter live feed on the station map, a **Heard me** button.
- **Share the transmitter** (FTX settings): the transmitter stays with the other receiver; FTX
  takes it only for its own transmissions, then gives it back. The other receiver keeps its
  microphone for SSB, the FTX waterfall goes on while it transmits, and the other receivers run
  as in duplex during FTX transmissions.
- **Rx frequency window** above Band activity (as in WSJT-X): the decodes at the RX frequency,
  the messages to my call and my transmissions; a check box in the settings shows it, the border
  is dragged by hand. Distances in km or miles as in Band activity.
- **Band activity filters**: Show All / CQ-73 / To me / both, Hide worked, DX only, a continent,
  a country or call text. Rows are hidden, not removed; messages to my call are hidden only by
  Show.
- **RX=TX** after Auto seq: receive and transmit on one audio frequency.
- **FTX in the receiver applet's mode list**; another mode picked there leaves FTX (frequency,
  filter and span as before FTX).
- A click or double-click on the station map works again (double-click calls the station).
- **Mini-Pan**: the RX (green) and TX (red) bands of FTX.

### Noise reduction

- **The receivers' own noise reduction and the NR button are back** (the change of build 1163
  undone).
- **NR2 works in CW and the digital modes again.** In CW the receiver row offers NR2 only; in
  the other modes, digital included, all three.
- **Memory**: each receiver remembers its noise reduction separately for CW and for the other
  modes; the common methods (NR4, MNR, RN2, BNR) are remembered per mode group (CW, SSB, AM, FM;
  digital always off).

### Panadapter and controls

- While transmitting, only the transmitting receiver's panadapter switches to its TX view; the
  others keep receiving.
- **Marker data** in a translucent dark box; the shortcut **Show Markers Data Toggle** switches
  the marker data and Show Max in Filter together.
- **Fine tuning with the mouse wheel**: one tenth of the step while Ctrl (or Shift) is held;
  the key is chosen in the shortcuts window.
- **Appearance → Show DRM Button** (off by default): the DRM button on the applet bar.

### Other

- **MON** with a receiver heard while transmitting: the squeak on the modulation is gone.
- **TCI**: a click on a spot sends the callsign to TCI clients (loggers such as UCXLog), for any
  radio; also from the DX Cluster window.
- **Ulanzi Dial D100H over Bluetooth** is recognised; why a device at the dial's IDs is set
  aside is written to the log.

## Not tested on a radio

Not confirmed yet:
- diversity (Protocol 2 and Protocol 1), the Div View window;
- PSK Reporter's "Heard me", Share the transmitter, the Rx frequency window, the Band activity
  filters, RX=TX, the Mini-Pan bands;
- the noise reduction memory, NR2 in CW;
- the TCI callsign with a logger, the Ulanzi D100H.

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).
For a drawing problem (a window that stays on the screen, a menu that does not open), add a
screenshot.

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-1203`. License: GPL v3.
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
Mixer and Adaptive Null Estimator of WDSP 2.2.0 by Warren Pratt, NR0V
(`third_party/wdsp/AETHERSDR-PATCHES.md`).
