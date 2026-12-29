# Ater-ugly_fork build 1216

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build1216-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build1216-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-1216-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-1216-macOS-arm64.dmg` | open the disk image and double-click **Install AetherSDR**; read **READ ME FIRST** if macOS blocks the first start |

Windows, upgrading from build 1203: copy `AetherSDR.exe` only (and, if you keep them, the
diversity guides in `Docs`, updated). From build 1163: the same. From build 1142: also the seven
copies of the FT8 library `libftx-part1.dll` ... `libftx-part3.dll`, `libftx-file0.dll` ...
`libftx-file3.dll` (without them the program makes its own copies in its data folder);
`ALLCALL7.TXT` is no longer needed. From build 1123 or 1120: copy `libftx.dll` too. From build
1103: also the `models` folder. From an older build: unpack the whole archive.

## New since build 1203

### Noise reduction

- **Two neural noise reductions for CW**, each receiver its own: the NNR models trained on
  telegraphy, **CW Standard** and **CW Premium** (Premium follows the keying more closely, at
  about twice the processor). Right-click the receiver's noise reduction button in CW: **NR2** /
  **NNR CW Standard** / **NNR CW Premium**; the button reads NR2 / NNR / NNR+. The strength is the
  NNR slider in AetherRX. The voice models and their choice are as before. The CW decoder gets the
  cleaned audio when one is on.

### Diversity

- **Passband Auto** (a third choice beside Wideband and Passband): the estimator finds the
  interference in the passband by itself -- a neural network tells it from the wanted signal, so
  no Acquire is needed. The voice model in the voice modes, the CW model in CW; in the data modes
  it works as Wideband. New lamps: **SEARCH**, and **NO NNR** when the network cannot run at the
  sample rate (use Passband there). The guide (`Docs`) is updated.
- **Linux and macOS:** the adaptive null estimator now starts (an error in the library's
  portability layer kept it from starting there).
- The applet's button on the applet bar is now named **DIV**.

### Radio

- **Disable audio amplifier** (Setup -> Radio -> *your model*, with the microphone and connector
  options): switches the radio's audio amplifier for the rear speaker jacks off. Shown only for
  the radios that have one (the Orion MkII boards: 7000DLE, 8000DLE; the G2), over Protocol 2.
- **Odyssey-3:** the per-band limits of the drive scale moved into the radio's firmware; the
  program now sends the full scale on every band. **Use it with the Odyssey-3 firmware that has
  these limits**: with an older firmware the drive on 160 ... 20 m and the other bands would be
  higher than before at the same settings. The PA Level calibration stays in % of the full scale.

### Applet panel

- The shortcut **Detached Applet Panel Show / Hide** no longer takes the focus away from the
  main window, either way.
- The detached panel comes back where it was and at its size after every hiding -- by the
  shortcut or by its X.
- With no applet open on the panel, the scroll bar is hidden, and a detached panel's window
  shrinks to the height of its buttons (its height comes back when an applet is opened).

### Other

- **Ulanzi Dial on Windows over Bluetooth:** turning and pressing the dial are recognised (the
  reports of each of its collections are read with their report ID).

## Not tested on a radio

Not confirmed yet:
- NNR CW Standard / Premium;
- diversity Passband Auto; the diversity estimator on Linux and macOS;
- Disable audio amplifier;
- the Odyssey-3 drive with the new firmware;
- the Ulanzi Dial over Bluetooth on Windows.

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).
For a drawing problem (a window that stays on the screen, a menu that does not open), add a
screenshot.

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-1216`. License: GPL v3.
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
