# Ater-ugly_fork build 1163

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build1163-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build1163-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-1163-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-1163-macOS-arm64.dmg` | open the disk image and double-click **Install AetherSDR**; read **READ ME FIRST** if macOS blocks the first start |

Windows, upgrading from build 1142: copy `AetherSDR.exe` and the seven copies of the FT8 library
`libftx-part1.dll` ... `libftx-part3.dll`, `libftx-file0.dll` ... `libftx-file3.dll` (without them
the program makes its own copies in its data folder). `ALLCALL7.TXT` is no longer needed and can
be deleted. From build 1123 or 1120: copy `libftx.dll` too. From build 1103: also the `models`
folder. From an older build: unpack the whole archive.

## New since build 1142

### FT8 / FT4 decoder (FTX window)

On a reference recording of a busy 40 m period this build decodes 66 stations in about 1 s
(early decode 0.5 s); MSHV with 6 threads decodes 68 in 3 s on the same file. Build 1142
decoded about 38 on the same signal.

- **No more time jumps in the received audio.** The samples of a period were placed by a clock
  that moved by fractions of a millisecond all the time: a sample was skipped or written twice
  several times a second, which cost several dB of SNR and about a third of the decodes. They now
  follow one another within a period. With a receiver clock slightly faster than the PC's, the
  time base also jumped by 50 ms in the middle of a period every few minutes and that period lost
  most of its decodes; fixed too.
- **Louder decoder input** (the level the decoder expects): a few more decodes.
- **The multi-threaded FT8 decoder (MTD) of build 1142 is removed**, together with its option
  and `ALLCALL7.TXT`: it decoded fewer stations than the standard decoder and crashed on some
  computers. Instead the **standard decoder splits the band into parts and decodes them at the
  same time** (up to 4 parts, one per two processor cores, chosen automatically). Callsigns
  learned in one part (for example `PJ4/K1ABC`, later sent as a hash) are known to all parts.
- **Stations appear in the list as they are decoded**, not after the whole decode.
- **"AP decoding"** moved to the right of "Early decode (FT8)".

### Recording and decoding WAV files

- **Save WAVs** (FTX settings): the decoder input of every period into
  `%USERPROFILE%\AetherSDR-FTX\save\yymmdd_hhmmss.wav` (12 kHz, 16 bit, as WSJT-X "Save All").
- **Decode WAV...**: decodes WAV files (also WSJT-X / MSHV "Save All"; 12 / 24 / 48 kHz,
  16 / 24 / 32-bit or float) like periods of the receiver with the current settings; the decodes
  and the times go to `AetherSDR-FTX\wavtest\decodes-<date>.txt`, opened at the end. Files are
  decoded in their own thread with their own copies of the library, so live reception goes on
  undisturbed while a batch runs.

### Time correction

- **One time correction for all modes** (FT8 / FT4 / WSPR and JS8): the value typed, "Auto time
  correction" and the saved automatic value are shared by both windows.
- While "Auto time correction" is on, the **"Time corr., ms" field is greyed out and shows the
  correction applied now** (by hand plus automatic), in the JS8 window too.

### FTX window

- The clock on the right no longer makes the row jump with every second.
- The "WSPR" button shows its whole label; the band and frequency lists show their text centred;
  the frequency list is only as wide as "1999.000" needs.

### RTTY

- **Log button** in the RTTY keyboard: the QSO with the Call field, filled in and editable
  (RST 599 / 599, name, QTH, locator, comment, start and end in UTC, frequency, power), goes to
  the same ADIF log as FT8 (`AetherSDR-FTX\wsjtx_log.adi`), to your logger by the WSJT-X UDP
  protocol (the FTX window's UDP settings; Log4OM, JTAlert, ...) and to QRZ.com when an API key
  is set in the FTX settings.
- `%m` in the macros takes **My call of the FTX window** when it is not set in the Macros dialog
  (it stayed empty before).

### Noise reduction

- **All noise reductions work on the common audio again**, one for all receivers: NR2 (the same
  in every receiver at once), NR4, MNR, RN2, BNR, NNR, DFNR; one at a time. The receiver row's
  NR button is gone: switch them in the noise reduction applet, AetherRX, on the flag, with
  shortcuts, MIDI, CAT or TCI ("on" brings back the last method used).

### FreeDV Reporter

- Takes My call and My locator of the FTX window when they are set nowhere else (they were not
  found before).

## Not tested on a radio

Not confirmed yet:
- the parts of the band and the shared callsigns; the time base without the mid-period jump;
  Decode WAV during reception;
- the RTTY Log button with a logger and QRZ.com;
- the noise reductions on the common audio, NR2 on all receivers at once;
- from build 1142: the WSJT-X UDP protocol with a logger, the station map, the RTTY fixes and
  scope, the SWR protection.

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).
For a drawing problem (a window that stays on the screen, a menu that does not open), add a
screenshot.

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-1163`. License: GPL v3.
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
